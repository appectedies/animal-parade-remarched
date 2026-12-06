"""Puts a release folder together (tools/make-release.sh runs it):

    python3 tools/release/assemble.py OUT KIT RECOMPILER ZIG_DIR DEPS_DIR WIT_DIR WIT_SOURCE

OUT gets what a player needs and nothing else: the launcher program, the setup, the config, the
mod tools, the prebuilt kit (no game code), the recompiler, a Zig trimmed to x86-64 Linux with
glibc, and licenses/ with the licence of everything bundled. DEPS_DIR is the kit build's _deps
folder (the fetched libraries' licences come from there). WIT_DIR is the unpacked official Linux
download of Wiimms ISO Tools: its wit goes in unmodified as bin/wit, with its GPL licence and a note
naming WIT_SOURCE, the source archive released beside the tarball. Run from the repository's top folder.
"""
import shutil
import sys
from pathlib import Path

REPO = Path.cwd()
FROM_REPO = ["README.md", "LICENSE.md", "SWITCHES.md", "animal-parade-config.toml", "tools/setup.py"]
SKIP_MODDING = {"__pycache__", ".git"}
# Zig: only what building C/C++ for x86-64 Linux with glibc needs
ZIG_DROP = ["doc", "lib/docs", "lib/libtsan", "lib/libc/mingw", "lib/libc/musl", "lib/libc/wasi",
            "lib/libc/darwin", "lib/libc/netbsd", "lib/libc/freebsd", "lib/libc/openbsd"]
ZIG_LIBC_INCLUDE_KEEP = {"generic-glibc", "x86-linux-gnu", "x86-linux-any", "any-linux-any"}
LICENSE_NAMES = ("LICENSE", "LICENSE.txt", "LICENSE.TXT", "LICENSE.md", "COPYING", "COPYING.txt",
                 "LICENSE.MIT", "COPYRIGHT")


def copy_modding(dest):
    src = REPO / "modding"
    ignored = set(l.strip().lstrip("/") for l in (src / ".gitignore").read_text().splitlines()
                  if l.strip() and not l.startswith("#")) if (src / ".gitignore").is_file() else set()

    def ignore(folder, names):
        rel = Path(folder).relative_to(src)
        out = {n for n in names if n in SKIP_MODDING}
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
    for d in sorted(Path(deps).glob("*-src")):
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


def main():
    out, kit, recompiler, zig, deps, wit = (Path(a).resolve() for a in sys.argv[1:7])
    wit_source = Path(sys.argv[7]).name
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
    size = sum(f.stat().st_size for f in out.rglob("*") if f.is_file() and not f.is_symlink())
    print(f"assembled {out} ({size // 1000000} MB)")


if __name__ == "__main__":
    main()
