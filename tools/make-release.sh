#!/bin/sh
# make-release.sh ZIG_DIR VERSION WIT_DIR WIT_SOURCE [APPIMAGE_RUNTIME]: the Linux x64 release, as release/AnimalParadeRemarched-vVERSION-Linux-x64/
# and the same as a .tar.xz beside it. Builds the kit (tools/build-kit.sh) and a portable recompiler
# with Zig in Valve's Steam Runtime "sniper" SDK container (needs docker), then assembles the folder
# (tools/release/assemble.py). Run from the repository's top folder; ZIG_DIR is the unpacked Zig,
# WIT_DIR the unpacked official wit download (wit-v*-x86_64), WIT_SOURCE its source archive (.txz),
# which is copied beside the tarball to be released with it (wit is GPL: its source goes along).
# With APPIMAGE_RUNTIME (the type-2 runtime), the same folder is also packed as an AppImage
# (tools/release/make-appimage.sh: needs mksquashfs and rsvg-convert).
#
# The kit is built with profile-guided optimisation when there is a profile: kit-build/pgo.profdata
# (tools/kit/pgo-train.sh makes it), or KIT_PROFILE=FILE; KIT_PROFILE= (empty) builds without one.
# On the Steam Deck that is the difference between a steady 30 fps and dropped frames in town.
#
# The release brings its own Python (players need none): PYTHON=<python-build-standalone
# cpython-3.*-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz> and WHEELS=<a folder with the
# numpy and Pillow wheels for that Python (manylinux, x86_64)>, both required.
set -e
zig=$(cd "${1:?usage: tools/make-release.sh ZIG_DIR VERSION WIT_DIR WIT_SOURCE [APPIMAGE_RUNTIME]}" && pwd)
usage="usage: tools/make-release.sh ZIG_DIR VERSION WIT_DIR WIT_SOURCE [APPIMAGE_RUNTIME]"
ver=${2:?$usage}
wit=$(cd "${3:?$usage}" && pwd)
wit_source=${4:?$usage}
[ -x "$wit/bin/wit" ] && [ -f "$wit/gpl-2.0.txt" ] || { echo "$wit isn't the unpacked wit download"; exit 1; }
[ -f "$wit_source" ] || { echo "$wit_source doesn't exist"; exit 1; }
runtime=$5
[ -f "${PYTHON:-}" ] || { echo "PYTHON=<the python-build-standalone install_only_stripped archive> is needed"; exit 1; }
[ -d "${WHEELS:-}" ] && ls "$WHEELS"/numpy-*.whl "$WHEELS"/pillow-*.whl > /dev/null 2>&1 ||
  { echo "WHEELS=<a folder with the numpy and Pillow wheels> is needed"; exit 1; }
if [ -n "$runtime" ]; then
  [ -f "$runtime" ] || { echo "$runtime doesn't exist"; exit 1; }
  for t in mksquashfs rsvg-convert; do command -v $t > /dev/null || { echo "the AppImage needs $t"; exit 1; }; done
fi
name=AnimalParadeRemarched-v$ver-Linux-x64
out=release/$name
[ ! -e "$out" ] || { echo "$out exists: move it away first"; exit 1; }
mkdir -p release
here=$(pwd)
image=registry.gitlab.steamos.cloud/steamrt/sniper/sdk:latest

profile=${KIT_PROFILE-kit-build/pgo.profdata}
if [ -n "$profile" ] && [ -f "$profile" ]; then
  echo "== the kit (optimised with $profile)"
  # a profile from older runtime code still works, but helps less: say so
  trained=$(cat "$profile.commit" 2>/dev/null || true)
  if [ -z "$trained" ]; then
    echo "  (not known which commit it was trained at)"
  elif ! git cat-file -e "$trained^{commit}" 2>/dev/null; then
    echo "  (trained at $trained, which isn't in this repository's history: can't tell if it's current)"
  elif ! git diff --quiet "$trained" -- NWiiRecomp/nWiiRuntime tools/kit/CMakeLists.txt 2>/dev/null; then
    echo "  note: the runtime changed since the profile was trained (at $trained): consider tools/kit/pgo-train.sh again"
  fi
  KIT_PROFILE=$profile sh tools/build-kit.sh "$zig" "release/kit-$ver"
elif [ -n "$profile" ] && [ -n "${KIT_PROFILE+set}" ]; then
  echo "$profile doesn't exist"; exit 1
else
  echo "== the kit (no profile: KIT_PROFILE= or no kit-build/pgo.profdata)"
  KIT_PROFILE= sh tools/build-kit.sh "$zig" "release/kit-$ver"
fi

echo "== the recompiler (portable: Zig, glibc 2.31)"
# (built in the kit's own build folder: it links the runtime, with the same compiler and libraries)
docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -e ZIG_GLOBAL_CACHE_DIR="$here/kit-build/zig-cache" \
    -v "$here:$here" -v "$zig:$zig:ro" -w "$here" "$image" sh -c '
  cmake --build kit-build/cmake --target nwiirecomp -j"$(nproc)" > kit-build/recompiler-build.log 2>&1' ||
  { echo "the recompiler didn't build: see kit-build/recompiler-build.log"; exit 1; }

echo "== assembling"
python3 tools/release/assemble.py "$out" "release/kit-$ver" kit-build/cmake/nWiiRecomp/nwiirecomp "$zig" kit-build/cmake/_deps "$wit" "$wit_source" "$PYTHON" "$WHEELS"
cp "$wit_source" release/
echo "$ver" > "$out/VERSION"  # (the launcher passes it to the game: its menu shows it, and looks for newer)

python3 tools/release/neutral_paths.py "$out" "$zig"

echo "== packing"
tar -C release --owner=0 --group=0 --numeric-owner -cJf "release/$name.tar.xz" "$name"
if [ -n "$runtime" ]; then
  echo "== the AppImage"
  sh tools/release/make-appimage.sh "$out" "$runtime"
fi
ls -l "release/$name.tar.xz" "release/$(basename "$wit_source")"
