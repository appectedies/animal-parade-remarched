"""Puts the Windows release folder together (tools/make-release-win.sh runs it):

    python3 tools/release/assemble_win.py OUT KIT RECOMPILER STARTER ZIG_DIR DEPS_DIR WIT_DIR WIT_SOURCE PYTHON WHEELS

As tools/release/assemble.py does for Linux, with Windows' own pieces: KIT and RECOMPILER from
tools/build-win.sh, STARTER the "Animal Parade Remarched.exe" that starts the launcher
(tools/release/windows/starter.c), ZIG_DIR the unpacked official Zig for Windows (x86-64), WIT_DIR the
unpacked official Windows download of Wiimms ISO Tools (cygwin64: its bin/ holds wit.exe and the Cygwin
DLLs it needs), PYTHON a python-build-standalone "install_only_stripped" archive for x86-64 Windows (kept with
Tcl/Tk: the launcher's windows are tkinter's) and WHEELS a folder with numpy's and Pillow's wheels for
it (win_amd64). Run from the repository's top folder.
"""
import shutil
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import assemble   # noqa: E402  (the Linux release's helpers: the mod tools, licences)

REPO = Path.cwd()
NAME = "Animal Parade Remarched"
# Zig: only what building C/C++ for x86-64 Windows (MinGW) needs
ZIG_DROP = ["doc", "lib/docs", "lib/libtsan", "lib/libc/musl", "lib/libc/wasi", "lib/libc/glibc",
            "lib/libc/darwin", "lib/libc/netbsd", "lib/libc/freebsd", "lib/libc/openbsd"]
ZIG_LIBC_INCLUDE_KEEP = {"any-windows-any", "x86_64-windows-gnu", "x86-windows-any", "generic-mingw"}
# Python: only what the setup, the launcher (tkinter) and the mod tools use
PYTHON_DROP = ["include", "libs", "Scripts", "tcl/tk*/demos", "Lib/test", "Lib/idlelib", "Lib/turtledemo",
               "Lib/ensurepip", "Lib/pydoc_data", "Lib/site-packages/pip", "Lib/site-packages/pip-*"]


def copy_zig(src, dest):
    shutil.copytree(src, dest)
    for rel in ZIG_DROP:
        if (dest / rel).exists():
            shutil.rmtree(dest / rel)
    inc = dest / "lib/libc/include"
    for d in inc.iterdir():
        if d.is_dir() and d.name not in ZIG_LIBC_INCLUDE_KEEP:
            shutil.rmtree(d)


# what wit.exe loads (and they in turn): the rest of the download's DLLs are for its other programs
WIT_DLLS = ["cygwin1.dll", "cygz.dll", "cygncursesw-10.dll", "cygcrypto-1.1.dll"]


def copy_wit(wit, source_name, out):
    """wit.exe and the Cygwin DLLs it needs, unmodified, with the licence and where the source is."""
    for name in ["wit.exe", *WIT_DLLS]:
        if not (wit / "bin" / name).is_file():
            sys.exit(f"{wit / 'bin' / name} is missing")
        shutil.copy2(wit / "bin" / name, out / "bin" / name)
    shutil.copy2(wit / "gpl-2.0.txt", out / "licenses/wit-GPL-2.0.txt")
    (out / "licenses/wit-README.txt").write_text(
        f"bin/wit.exe is Wiimms ISO Tools' wit ({wit.name}), by Dirk Clemens (Wiimm), unmodified, from the\n"
        "official download at https://wit.wiimm.de. It is free software under the GNU General Public\n"
        "License, version 2 or (at your option) any later version: see wit-GPL-2.0.txt.\n\n"
        "It is a separate program: the setup runs it only to read your disc image. Its complete source\n"
        f"code is published beside this release as {source_name} (the official source archive,\n"
        "also at https://download.wiimm.de/source/wiimms-iso-tools/).\n\n"
        "The DLLs beside it come unmodified from the same download, which takes them from the Cygwin\n"
        "project (https://cygwin.com; each package's source is at https://cygwin.com/packages/):\n"
        "cygwin1.dll (the Cygwin runtime: LGPL version 3 with Cygwin's linking exception), cygz.dll (zlib:\n"
        "zlib licence), cygncursesw-10.dll (ncurses: MIT-style) and cygcrypto-1.1.dll (OpenSSL 1.1: the\n"
        "OpenSSL and SSLeay licences).\n", newline="\r\n")


def copy_python(archive, wheels, out):
    dest = out / "python"
    with tarfile.open(archive) as t:
        t.extractall(out, filter="data")   # (the archive holds python/)
    if not (dest / "python.exe").is_file():
        sys.exit(f"{archive} isn't a python-build-standalone install_only archive for Windows")
    for pattern in PYTHON_DROP:
        for f in dest.glob(pattern):
            shutil.rmtree(f) if f.is_dir() else f.unlink()
    site = dest / "Lib/site-packages"
    names = []
    for whl in sorted(Path(wheels).glob("*win_amd64.whl")):
        with zipfile.ZipFile(whl) as z:
            z.extractall(site)
        names.append(whl.name.split("-")[0].lower())
    if sorted(names) != ["numpy", "pillow"]:
        sys.exit(f"{wheels} should hold numpy's and Pillow's win_amd64 wheels (found: {names})")
    for d in [*site.glob("*.data"), *site.glob("*/tests"), *site.glob("*/*/tests"), *site.glob("numpy/f2py")]:
        shutil.rmtree(d)
    for d in list(dest.rglob("__pycache__")):
        shutil.rmtree(d)
    lic = out / "licenses"
    shutil.copy2(dest / "LICENSE.txt", lic / "python-PSF.txt")
    shutil.copy2(REPO / "tools/release/Apache-2.0.txt", lic / "python-openssl-Apache-2.0.txt")
    for name in names:
        dist = next(site.glob(f"{name}-*.dist-info"), None)
        for f in (dist / "licenses").rglob("*") if dist and (dist / "licenses").is_dir() else []:
            if f.is_file():
                shutil.copy2(f, lic / f"{name}-{'-'.join(f.relative_to(dist / 'licenses').parts)}")
    version = Path(archive).name.split("-")[1].split("+")[0]
    (lic / "python-README.txt").write_text(
        f"python/ is CPython {version} as built by the python-build-standalone project\n"
        f"(https://github.com/astral-sh/python-build-standalone, {Path(archive).name}),\n"
        "unmodified except that parts this release doesn't use were left out (IDLE, pip, the test suite,\n"
        "headers). CPython is under the Python Software Foundation License: python-PSF.txt, which also lists\n"
        "the licences of code included in CPython itself, among them Tcl/Tk (BSD-style), which the launcher's\n"
        "windows use.\n\n"
        "Built into it are these libraries, all under permissive licences: OpenSSL (Apache License 2.0:\n"
        "python-openssl-Apache-2.0.txt), SQLite (public domain), libffi (MIT), zlib (zlib), bzip2 (BSD-style),\n"
        "xz/liblzma (0BSD), mpdecimal (BSD-2-Clause) and Expat (MIT). vcruntime140.dll and vcruntime140_1.dll\n"
        "are Microsoft's Visual C++ runtime, which Python is built with and which programs may include for\n"
        "their users (Microsoft's redistribution terms).\n\n"
        "Installed in it, unmodified apart from their test suites: numpy (https://numpy.org, BSD-3-Clause and\n"
        "the licences of what its wheel bundles: numpy-*.txt) and Pillow (https://python-pillow.org, MIT-CMU,\n"
        "with the licences of the image libraries its wheel bundles: pillow-*). The mod tools use them for\n"
        "models and images; the setup needs only Python itself.\n", newline="\r\n")
    return version


def main():
    out, kit, recompiler, starter, zig, deps, wit = (Path(a).resolve() for a in sys.argv[1:8])
    wit_source = Path(sys.argv[8]).name
    python_archive, wheels = Path(sys.argv[9]).resolve(), Path(sys.argv[10]).resolve()
    if out.exists():
        sys.exit(f"{out} exists: move it away first")
    out.mkdir(parents=True)
    for rel in assemble.FROM_REPO:
        (out / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(REPO / rel, out / rel)
    shutil.copy2(REPO / "tools/release/recomplauncher.json", out / "recomplauncher.json")
    shutil.copy2(REPO / "tools/release/windows/launcher.pyw", out / "tools/launcher.pyw")
    shutil.copy2(starter, out / f"{NAME}.exe")
    assemble.copy_modding(out / "modding")
    shutil.copytree(kit, out / "kit")
    (out / "bin").mkdir()
    shutil.copy2(recompiler, out / "bin/nwiirecomp.exe")
    copy_zig(zig, out / "zig")
    assemble.gather_licenses(out / "licenses", zig, deps)
    copy_wit(wit, wit_source, out)
    shutil.copytree(REPO / "NWiiRecomp/third_party/dolphin-sigdb", out / "NWiiRecomp/third_party/dolphin-sigdb")
    shutil.copy2(REPO / "NWiiRecomp/third_party/dolphin-sigdb/COPYING", out / "licenses/dolphin-sigdb-GPL-2.0.txt")
    print(f"bundled Python {copy_python(python_archive, wheels, out)} with numpy and Pillow")
    size = sum(f.stat().st_size for f in out.rglob("*") if f.is_file())
    print(f"assembled {out} ({size // 1000000} MB)")


if __name__ == "__main__":
    main()
