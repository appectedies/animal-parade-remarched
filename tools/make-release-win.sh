#!/bin/sh
# make-release-win.sh ZIG_DIR ZIG_WIN_DIR VERSION WIT_WIN_DIR WIT_SOURCE: the Windows x64 release, as
# release/AnimalParadeRemarched-vVERSION-Windows-x64/ and the same as a .zip beside it, made on Linux.
# ZIG_DIR is the unpacked Zig for Linux (it cross-compiles the kit, the recompiler and the starter:
# tools/build-win.sh), ZIG_WIN_DIR the unpacked official Zig for Windows (x86-64: it goes in the release,
# to build the game on the player's computer), WIT_WIN_DIR the unpacked official Windows download of
# wit, WIT_SOURCE its source archive (.txz; copied beside the zip: wit is GPL, its source goes along).
# PYTHON=<python-build-standalone cpython-3.*-x86_64-pc-windows-msvc-install_only_stripped.tar.gz> and
# WHEELS=<a folder with numpy's and Pillow's win_amd64 wheels for that Python> are required.
# DEPS=<a _deps folder of an earlier kit build> uses the libraries' sources there instead of fetching.
# The kit is optimised with kit-build/pgo.profdata when it's there, as in tools/make-release.sh
# (KIT_PROFILE=<file> another, KIT_PROFILE= none).
# Also needs rsvg-convert and ImageMagick (the icon) and zip. Run from the repository's top folder.
set -e
usage="usage: tools/make-release-win.sh ZIG_DIR ZIG_WIN_DIR VERSION WIT_WIN_DIR WIT_SOURCE"
zig=$(cd "${1:?$usage}" && pwd)
zigwin=$(cd "${2:?$usage}" && pwd)
ver=${3:?$usage}
wit=$(cd "${4:?$usage}" && pwd)
wit_source=${5:?$usage}
[ -f "$zigwin/zig.exe" ] || { echo "$zigwin isn't the unpacked Zig for Windows"; exit 1; }
ls "$wit"/bin/wit.exe > /dev/null 2>&1 || { echo "$wit isn't the unpacked wit download for Windows"; exit 1; }
[ -f "$wit_source" ] || { echo "$wit_source doesn't exist"; exit 1; }
[ -f "${PYTHON:-}" ] || { echo "PYTHON=<the python-build-standalone install_only_stripped archive for Windows> is needed"; exit 1; }
[ -d "${WHEELS:-}" ] && ls "$WHEELS"/numpy-*win_amd64.whl "$WHEELS"/pillow-*win_amd64.whl > /dev/null 2>&1 ||
  { echo "WHEELS=<a folder with numpy's and Pillow's win_amd64 wheels> is needed"; exit 1; }
name=AnimalParadeRemarched-v$ver-Windows-x64
out=release/$name
[ ! -e "$out" ] || { echo "$out exists: move it away first"; exit 1; }
[ ! -e "release/kit-win-$ver" ] || { echo "release/kit-win-$ver exists: move it away first"; exit 1; }
mkdir -p release

echo "== the kit and the recompiler (cross-compiled with Zig)"
mkdir -p kit-build/win
profile=${KIT_PROFILE-kit-build/pgo.profdata}
if [ -n "$profile" ] && [ ! -f "$profile" ]; then
  [ -z "${KIT_PROFILE+set}" ] || { echo "$profile doesn't exist"; exit 1; }
  echo "  note: no kit-build/pgo.profdata: the game will be slower"
  profile=
fi
KIT_PROFILE=$profile sh tools/build-win.sh "$zig" nwiirecomp AnimalParade > kit-build/win/build.log 2>&1 || true
[ -f kit-build/win/cmake/nWiiRecomp/nwiirecomp.exe ] ||
  { echo "the recompiler didn't build: see kit-build/win/build.log"; exit 1; }
# (the stand-in program has no game code, so its link fails by design: only its objects are kept)
python3 tools/kit/collect.py kit-build/win/cmake "release/kit-win-$ver" ${profile:+"$profile"}

echo "== the starter (with the icon: tools/release/icon.svg as a .ico)"
rsvg-convert -w 256 -h 256 tools/release/icon.svg -o kit-build/win/icon-256.png
magick kit-build/win/icon-256.png -define icon:auto-resize=256,64,48,32,16 kit-build/win/starter.ico
cp tools/release/windows/starter.rc kit-build/win/starter.rc
"$zig/zig" cc -target x86_64-windows-gnu -O2 -municode -Wl,--subsystem,windows \
  tools/release/windows/starter.c kit-build/win/starter.rc -o kit-build/win/starter.exe

echo "== assembling"
python3 tools/release/assemble_win.py "$out" "release/kit-win-$ver" kit-build/win/cmake/nWiiRecomp/nwiirecomp.exe \
  kit-build/win/starter.exe "$zigwin" "${DEPS:-kit-build/win/cmake/_deps}" "$wit" "$wit_source" "$PYTHON" "$WHEELS"
cp "$wit_source" release/
printf '%s\r\n' "$ver" > "$out/VERSION"

python3 tools/release/neutral_paths.py "$out" "$zig"

echo "== packing"
(cd release && rm -f "$name.zip" && zip -qr9 "$name.zip" "$name")
ls -l "release/$name.zip"
