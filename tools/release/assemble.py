"""Puts a release folder together (tools/make-release.sh runs it):

    python3 tools/release/assemble.py OUT KIT RECOMPILER ZIG_DIR DEPS_DIR WIT_DIR WIT_SOURCE PYTHON WHEELS

OUT gets what a player needs and nothing else: the launcher program, the setup, the config, the
mod tools, the prebuilt kit (no game code), the recompiler, a Zig trimmed to x86-64 Linux with
glibc, Dolphin's SDK signature database (NWiiRecomp/third_party/dolphin-sigdb, read while
translating), and licenses/ with the licence of everything bundled. DEPS_DIR is the kit build's _deps
folder (the fetched libraries' licences come from there). WIT_DIR is the unpacked official Linux
download of Wiimms ISO Tools: its wit goes in unmodified as bin/wit, with its GPL licence and a note
naming WIT_SOURCE, the source archive released beside the tarball. PYTHON is a python-build-standalone
"install_only_stripped" archive (x86-64 Linux): it goes in as python/, trimmed, with the wheels in the
folder WHEELS (numpy and Pillow, for the mod tools' models and images) unpacked into it, so a player
needs no Python of their own. Run from the repository's top folder.
"""
import shutil
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

REPO = Path.cwd()
FROM_REPO = ["README.md", "LICENSE.md", "SWITCHES.md", "animal-parade-config.toml", "tools/setup.py"]
SKIP_MODDING = {"__pycache__", ".git", "tests"}
# Zig: only what building C/C++ for x86-64 Linux with glibc needs
ZIG_DROP = ["doc", "lib/docs", "lib/libtsan", "lib/libc/mingw", "lib/libc/musl", "lib/libc/wasi",
            "lib/libc/darwin", "lib/libc/netbsd", "lib/libc/freebsd", "lib/libc/openbsd"]
ZIG_LIBC_INCLUDE_KEEP = {"generic-glibc", "x86-linux-gnu", "x86-linux-any", "any-linux-any"}
# Python: only what the setup and the mod tools use (no Tcl/Tk, IDLE, pip, headers, terminfo, tests;
# bin/python3 is linked statically, so the shared library is a second copy)
PYTHON_DROP = ["include", "share", "lib/pkgconfig", "lib/itcl*", "lib/tcl*", "lib/tk*", "lib/thread*",
               "lib/libtcl*", "lib/libtk*", "lib/libpython*", "bin/idle*", "bin/pip*", "bin/pydoc*", "bin/*-config"]
PYTHON_LIB_DROP = ["test", "idlelib", "tkinter", "turtledemo", "turtle.py", "ensurepip", "pydoc_data",
                   "config-*", "site-packages/pip", "site-packages/pip-*", "lib-dynload/_tkinter*",
                   "lib-dynload/_dbm*"]
LICENSE_NAMES = ("LICENSE", "LICENSE.txt", "LICENSE.TXT", "LICENSE.md", "COPYING", "COPYING.txt",
                 "LICENSE.MIT", "COPYRIGHT")


def copy_modding(dest):
    src = REPO / "modding"
    ignored = set(l.strip().lstrip("/") for l in (src / ".gitignore").read_text().splitlines()
                  if l.strip() and not l.startswith("#")) if (src / ".gitignore").is_file() else set()

    def ignore(folder, names):
        rel = Path(folder).relative_to(src)
        out = {n for n in names if n in SKIP_MODDING}
        if rel.as_posix() == "mods":
            out |= {n for n in names if n.startswith("test-")}   # set up a save for testing: not for players
        for n in names:
            path = (rel / n).as_posix()
            if any(Path(path).match(pat) for pat in ignored):
                out.add(n)   # files made from the player's game (gitignored): never shipped
        return out
    shutil.copytree(src, dest, ignore=ignore)


def copy_zig(src, dest):
    shutil.copytree(src, dest, symlinks=True)
    for rel in ZIG_DROP:
        if (dest / rel).exists():
            shutil.rmtree(dest / rel)
    inc = dest / "lib/libc/include"
    for d in inc.iterdir():
        if d.is_dir() and d.name not in ZIG_LIBC_INCLUDE_KEEP:
            shutil.rmtree(d)


def embedded_notice(src):
    """Lua keeps its licence (MIT) as a comment at the end of src/lua.h: that block."""
    h = src / "src/lua.h"
    if not h.is_file():
        return None
    lines = h.read_text(errors="replace").splitlines()
    start = max((i for i, l in enumerate(lines) if l.startswith("* Copyright (C)")), default=None)
    if start is None:
        return None
    end = next((i for i in range(start, len(lines)) if lines[i].strip() == "*/"), len(lines))
    return "\n".join(l[2:] if l.startswith("* ") else l.lstrip("*") for l in lines[start:end]) + "\n"


def gather_licenses(dest, zig, deps):
    dest.mkdir()
    shutil.copy2(REPO / "NWiiRecomp/LICENSE", dest / "NWiiRecomp.txt")
    shutil.copy2(REPO / "modding/LICENSE", dest / "animal-parade-remarched-modding-MIT.txt")
    shutil.copy2(zig / "LICENSE", dest / "zig.txt")
    for name, rel in (("libc++.txt", "lib/libcxx/LICENSE.TXT"), ("libc++abi.txt", "lib/libcxxabi/LICENSE.TXT"),
                      ("libunwind.txt", "lib/libunwind/LICENSE.TXT")):
        if (zig / rel).is_file():
            shutil.copy2(zig / rel, dest / name)
    libraries = sorted(Path(deps).glob("*-src"))
    if not libraries:
        sys.exit(f"no libraries in {deps}, so their licences would be missing: pass DEPS=<the _deps folder the kit was built from>")
    for d in libraries:
        for n in LICENSE_NAMES:
            if (d / n).is_file():
                shutil.copy2(d / n, dest / (d.name[:-4] + ".txt"))
                break
        else:
            notice = embedded_notice(d)
            if notice:
                (dest / (d.name[:-4] + ".txt")).write_text(notice)
            else:
                print(f"note: no licence file found in {d.name}")


def copy_wit(wit, source_name, out):
    """wit, unmodified, with its licence (GPL v2 or later) and where its source is."""
    shutil.copy2(wit / "bin/wit", out / "bin/wit")
    shutil.copy2(wit / "gpl-2.0.txt", out / "licenses/wit-GPL-2.0.txt")
    (out / "licenses/wit-README.txt").write_text(
        f"bin/wit is Wiimms ISO Tools' wit ({wit.name}), by Dirk Clemens (Wiimm), unmodified, from the\n"
        "official download at https://wit.wiimm.de. It is free software under the GNU General Public\n"
        "License, version 2 or (at your option) any later version: see wit-GPL-2.0.txt.\n\n"
        "It is a separate program: the setup runs it only to read your disc image. Its complete source\n"
        f"code is published beside this release as {source_name} (the official source archive,\n"
        "also at https://download.wiimm.de/source/wiimms-iso-tools/).\n")


def copy_python(archive, wheels, out):
    dest = out / "python"
    with tarfile.open(archive) as t:
        t.extractall(out, filter="data")   # (the archive holds python/)
    if not (dest / "bin/python3").is_file():
        sys.exit(f"{archive} isn't a python-build-standalone install_only archive")
    lib = next(dest.glob("lib/python3.*"))
    for pattern, root in [(x, dest) for x in PYTHON_DROP] + [(x, lib) for x in PYTHON_LIB_DROP]:
        for f in root.glob(pattern):
            shutil.rmtree(f) if f.is_dir() and not f.is_symlink() else f.unlink()
    site = lib / "site-packages"
    names = []
    for whl in sorted(Path(wheels).glob("*.whl")):
        with zipfile.ZipFile(whl) as z:
            z.extractall(site)
        names.append(whl.name.split("-")[0].lower())
    for d in [*site.glob("*.data"), *site.glob("*/tests"), *site.glob("*/*/tests"), *site.glob("numpy/f2py")]:
        shutil.rmtree(d)
    for d in dest.rglob("__pycache__"):
        shutil.rmtree(d)
    r = subprocess.run([str(dest / "bin/python3"), "-I", "-c",
                        "import sys, numpy, PIL.Image; print(sys.version.split()[0], numpy.__version__, PIL.__version__)"],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit("the bundled Python doesn't work:\n" + r.stderr)
    python_v, numpy_v, pillow_v = r.stdout.split()
    lic = out / "licenses"
    shutil.copy2(lib / "LICENSE.txt", lic / "python-PSF.txt")
    shutil.copy2(REPO / "tools/release/Apache-2.0.txt", lic / "python-openssl-Apache-2.0.txt")
    for name in names:
        dist = next(site.glob(f"{name}-*.dist-info"), None)
        for f in (dist / "licenses").rglob("*") if dist and (dist / "licenses").is_dir() else []:
            if f.is_file():
                shutil.copy2(f, lic / f"{name}-{'-'.join(f.relative_to(dist / 'licenses').parts)}")
    (lic / "python-README.txt").write_text(
        f"python/ is CPython {python_v} as built by the python-build-standalone project\n"
        f"(https://github.com/astral-sh/python-build-standalone, {Path(archive).name}),\n"
        "unmodified except that parts this release doesn't use were left out (Tcl/Tk, IDLE, pip, the test\n"
        "suite, headers). CPython is under the Python Software Foundation License: python-PSF.txt, which also\n"
        "lists the licences of code included in CPython itself.\n\n"
        "Built into it are these libraries, all under permissive licences: OpenSSL (Apache License 2.0:\n"
        "python-openssl-Apache-2.0.txt), SQLite (public domain), libffi (MIT), zlib (zlib), bzip2 (BSD-style),\n"
        "xz/liblzma (0BSD), mpdecimal (BSD-2-Clause), Expat (MIT), libuuid (BSD-3-Clause), ncurses (MIT-style)\n"
        "and libedit (BSD-3-Clause).\n\n"
        f"Installed in it, unmodified apart from their test suites: numpy {numpy_v} (https://numpy.org, BSD-3-Clause\n"
        f"and the licences of what its wheel bundles: numpy-*.txt) and Pillow {pillow_v}\n"
        "(https://python-pillow.org, MIT-CMU, with the licences of the image libraries its wheel bundles:\n"
        "pillow-*). The mod tools use them for models and images; the setup needs only Python itself.\n")
    return python_v


def main():
    out, kit, recompiler, zig, deps, wit = (Path(a).resolve() for a in sys.argv[1:7])
    wit_source = Path(sys.argv[7]).name
    python_archive, wheels = Path(sys.argv[8]).resolve(), Path(sys.argv[9]).resolve()
    if out.exists():
        sys.exit(f"{out} exists: move it away first")
    out.mkdir(parents=True)
    for rel in FROM_REPO:
        (out / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(REPO / rel, out / rel)
    for rel in ("animal-parade-remarched", "recomplauncher.json"):
        shutil.copy2(REPO / "tools/release" / rel, out / rel)
    copy_modding(out / "modding")
    shutil.copytree(kit, out / "kit")
    (out / "bin").mkdir()
    shutil.copy2(recompiler, out / "bin/nwiirecomp")
    copy_zig(zig, out / "zig")
    gather_licenses(out / "licenses", zig, deps)
    copy_wit(wit, wit_source, out)
    # Dolphin's signature database of the Wii SDK's functions (GPL-2.0-or-later, unmodified, with its
    # licence and README in its own folder): the recompiler reads it while translating, to name the SDK's
    # functions - and some named ones (GX matrix loads, heap, PADRead) are done natively, which without it
    # they weren't (a Steam Deck lost about a sixth of its speed in busy scenes)
    shutil.copytree(REPO / "NWiiRecomp/third_party/dolphin-sigdb", out / "NWiiRecomp/third_party/dolphin-sigdb")
    shutil.copy2(REPO / "NWiiRecomp/third_party/dolphin-sigdb/COPYING", out / "licenses/dolphin-sigdb-GPL-2.0.txt")
    print(f"bundled Python {copy_python(python_archive, wheels, out)} with numpy and Pillow")
    size = sum(f.stat().st_size for f in out.rglob("*") if f.is_file() and not f.is_symlink())
    print(f"assembled {out} ({size // 1000000} MB)")


if __name__ == "__main__":
    main()
