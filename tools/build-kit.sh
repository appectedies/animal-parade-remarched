#!/bin/sh
# build-kit.sh ZIG_DIR [KIT_DIR]: builds the prebuilt kit (the runtime and its libraries: no game
# code) with Zig inside Valve's Steam Runtime "sniper" SDK container, so it runs on any Linux with
# glibc 2.31 or newer (a Steam Deck), then gathers it into KIT_DIR (default kit/). Needs docker.
# ZIG_DIR is the unpacked Zig release (the folder holding the zig program). Run from the top folder.
#
# Profile-guided optimisation (tools/kit/pgo-train.sh does both):
#   KIT_INSTRUMENT=1    an instrumented kit, for training runs (in kit-build/cmake-gen)
#   KIT_PROFILE=FILE    the kit optimised with FILE (an llvm-profdata file under this folder), which
#                       goes in the kit as pgo.profdata: tools/setup.py compiles the game with it too
set -e
zig=$(cd "${1:?usage: tools/build-kit.sh ZIG_DIR [KIT_DIR]}" && pwd)
kit=${2:-kit}
here=$(pwd)
build=kit-build/cmake
flags=
if [ -n "$KIT_INSTRUMENT" ]; then
  build=kit-build/cmake-gen
  flags="-Xclang -fprofile-instrument=clang"   # (Zig ignores -fprofile-instr-generate; Clang itself takes this)
elif [ -n "$KIT_PROFILE" ]; then
  KIT_PROFILE=$(cd "$(dirname "$KIT_PROFILE")" && pwd)/$(basename "$KIT_PROFILE")
  case $KIT_PROFILE in "$here"/*) ;; *) echo "KIT_PROFILE must be under $here (the container sees only this folder)"; exit 1 ;; esac
  flags="-fprofile-instr-use=$KIT_PROFILE -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date"
fi
image=registry.gitlab.steamos.cloud/steamrt/sniper/sdk:latest
mkdir -p kit-build
# The profile flags reach the compiler through the wrapper, out of CMake's sight, so CMake wouldn't
# rebuild what was built with other ones (or another profile): the build is cleaned when they change.
stamp="$flags ${KIT_PROFILE:+$(sha256sum "$KIT_PROFILE" | cut -d' ' -f1)}"
clean=0
[ "$(cat "$build.flags" 2>/dev/null)" = "$stamp" ] || clean=1
# Zig builds for glibc 2.31 (the Steam Runtime's, and what tools/setup.py builds the game for on the
# player's machine), with its own C library and C++ headers. The container's system headers (X11,
# Wayland, PipeWire... for SDL) are searched last, only for what Zig doesn't have; on Debian some
# live in the multiarch folder, where CMake (with Zig as the compiler, it can't tell) is told to look for
# libraries too: else SDL leaves out X11 (Steam's Game Mode), ALSA and udev (controllers plugged in). $KIT_BUILD_FLAGS (the profile flags) is set only while building, not
# while CMake configures: its test programs must link as usual.
for t in cc c++; do
  printf '#!/bin/sh\nexec "%s/zig" %s -target x86_64-linux-gnu.2.31 -idirafter /usr/include -idirafter /usr/include/x86_64-linux-gnu $KIT_BUILD_FLAGS "$@"\n' "$zig" "$t" > "kit-build/zig-$t"
done
for t in ar ranlib; do
  printf '#!/bin/sh\nexec "%s/zig" %s "$@"\n' "$zig" "$t" > "kit-build/zig-$t"
done
chmod +x kit-build/zig-*
# bc7e, the texture cache's fast BC7 encoder, needs the ISPC compiler, which the container lacks: its
# objects are made here (ispc on this system) from the source CMake fetches, then handed in. Without
# ispc the kit has bc7enc only: slower, and its copies are another cache version than bc7e's.
bc7e=
if command -v ispc > /dev/null; then
  src=$build/_deps/bc7enc-src/bc7e.ispc
  if [ ! -f "$src" ]; then   # (the first time: CMake fetches it)
    docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -e BUILD="$build" -v "$here:$here" -v "$zig:$zig:ro" -w "$here" "$image" sh -c '
      cmake -S tools/kit -B "$BUILD" -DNWII_RUNTIME="$PWD/NWiiRecomp/nWiiRuntime" \
            -DCMAKE_C_COMPILER="$PWD/kit-build/zig-cc" -DCMAKE_CXX_COMPILER="$PWD/kit-build/zig-c++"' > "$build.fetch.log" 2>&1 || true
  fi
  if [ -f "$src" ]; then
    mkdir -p kit-build/bc7e
    ispc -O2 "$src" -o kit-build/bc7e/bc7e.o -h kit-build/bc7e/bc7e_ispc.h --target=sse2,sse4,avx2 --pic \
         --opt=fast-math --opt=disable-assertions --quiet
    bc7e=$here/kit-build/bc7e
  fi
fi
[ -n "$bc7e" ] || echo "warning: no ispc (or no bc7enc source): the kit's texture cache uses bc7enc"
docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -e ZIG_GLOBAL_CACHE_DIR="$here/kit-build/zig-cache" \
    -e BUILD="$build" -e FLAGS="$flags" -e CLEAN="$clean" -e BC7E="$bc7e" \
    -v "$here:$here" -v "$zig:$zig:ro" -w "$here" "$image" sh -c '
  cmake --fresh -S tools/kit -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DNWII_RUNTIME="$PWD/NWiiRecomp/nWiiRuntime" \
        -DCMAKE_C_COMPILER="$PWD/kit-build/zig-cc" -DCMAKE_CXX_COMPILER="$PWD/kit-build/zig-c++" \
        -DCMAKE_AR="$PWD/kit-build/zig-ar" -DCMAKE_RANLIB="$PWD/kit-build/zig-ranlib" \
        -DCMAKE_LIBRARY_ARCHITECTURE=x86_64-linux-gnu \
        -DNWII_BC7E_PREBUILT="$BC7E" \
        -DCMAKE_C_FLAGS=-g0 -DCMAKE_CXX_FLAGS=-g0 > "$BUILD.configure.log" 2>&1 &&
  { [ "$CLEAN" = 0 ] || cmake --build "$BUILD" --target clean > /dev/null; } &&
  export KIT_BUILD_FLAGS="$FLAGS" &&
  cmake --build "$BUILD" -j"$(nproc)" --target nwiiruntime > "$BUILD.build.log" 2>&1 &&
  { cmake --build "$BUILD" --target AnimalParade >> "$BUILD.build.log" 2>&1; true; }' ||
  { echo "the kit didn't build: see $build.configure.log and $build.build.log"; exit 1; }
printf '%s\n' "$stamp" > "$build.flags"
# (the stand-in program has no game code, so its link fails by design: only its main.cpp object is kept)
python3 tools/kit/collect.py "$build" "$kit" ${KIT_PROFILE:+"$KIT_PROFILE"}
