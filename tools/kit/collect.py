"""Gathers the kit from a configured and built tools/kit project (see tools/build-kit.sh):

    python3 tools/kit/collect.py BUILD_DIR KIT_DIR [PROFILE]

KIT_DIR gets lib/ (the static libraries, in link order), obj/ (the runtime's main, divti3), include/
(the headers the game's code is compiled with) and kit.json (compile flags, include folders, link
order and options), which tools/setup.py reads. Nothing of a game is in it.

PROFILE (the llvm-profdata file the kit was optimised with) goes in as pgo.profdata, named in kit.json
as "profile": tools/setup.py compiles the game's code with it as well. Its counts are how often parts
of the code ran in training runs; it holds no game data.
"""
import json
import re
import shlex
import shutil
import sys
from pathlib import Path

HEADER = {".h", ".hpp", ".hh", ".inl", ".ipp", ".hxx", ".tcc", ".def"}


def read_flags(path):
    out = {}
    for line in Path(path).read_text().splitlines():
        m = re.match(r"(CXX_FLAGS|CXX_DEFINES|CXX_INCLUDES) = (.*)", line)
        if m:
            out[m.group(1)] = shlex.split(m.group(2))
    return out


def own_flags(args):
    """The flags without profile ones (tools/build-kit.sh gives those to the compiler wrapper, not
    CMake; this is in case they come through): setup.py adds the kit's own profile back."""
    out = []
    for a in args:
        if a.startswith("-fprofile-instr-use=") or a in ("-Wno-profile-instr-unprofiled", "-Wno-profile-instr-out-of-date"):
            continue
        out.append(a)
    return out


def main():
    build, kit = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    profile = Path(sys.argv[3]).resolve() if len(sys.argv) > 3 else None
    if kit.exists():
        sys.exit(f"{kit} exists: move it away first")
    probe = build / "CMakeFiles/AnimalParade.dir"
    flags = read_flags(probe / "flags.make")
    (kit / "lib").mkdir(parents=True)
    (kit / "obj").mkdir()
    # include folders: copy their headers (only), each under include/<n>
    includes = []
    pending = flags.get("CXX_INCLUDES", [])
    for i, arg in enumerate(pending):
        if arg in ("-I", "-isystem") or not arg.startswith(("-I", "-isystem")):
            continue
        kind, path = ("-isystem", arg[len("-isystem"):]) if arg.startswith("-isystem") else ("-I", arg[2:])
        if not path and i + 1 < len(pending):
            path = pending[i + 1]
        src = Path(path)
        dest = Path("include") / f"{len(includes)}"
        for f in src.rglob("*"):
            if f.is_file() and f.suffix.lower() in HEADER or (f.is_file() and f.suffix == "" and "include" in f.parts):
                to = kit / dest / f.relative_to(src)
                to.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(f, to)
        includes.append([kind, dest.as_posix()])
    # the link line: "<compiler> <flags> main.o -o AnimalParade <libs and options>"
    link = shlex.split((probe / "link.txt").read_text().strip())
    libs, options = [], []
    for arg in link[1:]:
        if arg.endswith(".o"):
            continue
        if arg in ("-o", "AnimalParade"):
            continue
        p = (build / arg) if not Path(arg).is_absolute() else Path(arg)
        if arg.endswith(".a") and p.is_file():
            name = f"{len(libs):02d}-{p.name}"
            shutil.copy2(p, kit / "lib" / name)
            libs.append(f"lib/{name}")
        elif arg.startswith(("-L", "-Wl,-rpath")) or arg in ("-static-libstdc++", "-static-libgcc"):
            continue    # the container's library folders, and GCC's flags (Zig links its C++ library in)
        else:
            options.append(arg)
    # the program's own objects (the runtime's main, divti3.c): tools/setup.py links every one in obj/
    for o in probe.rglob("*.o"):
        shutil.copy2(o, kit / "obj" / (o.name.split(".")[0] + ".o"))
    doc = {"format": 1, "cxx_flags": own_flags(flags.get("CXX_FLAGS", [])), "defines": flags.get("CXX_DEFINES", []),
           "includes": includes, "libs": libs, "link_options": own_flags(options)}
    if profile:
        shutil.copy2(profile, kit / "pgo.profdata")
        doc["profile"] = "pgo.profdata"
    (kit / "kit.json").write_text(json.dumps(doc, indent=1) + "\n")
    size = sum(f.stat().st_size for f in kit.rglob("*") if f.is_file())
    print(f"kit: {len(libs)} libraries, {len(includes)} include folders, {size // 1000000} MB in {kit}")


if __name__ == "__main__":
    main()
