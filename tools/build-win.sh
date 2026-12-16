#!/bin/sh
# build-win.sh ZIG_DIR [TARGET...]: the kit (tools/kit: the runtime and its libraries, the recompiler)
# for Windows x64, cross-compiled with Zig from Linux (x86_64-windows-gnu: Zig's own MinGW-w64 C library
# and LLVM's libc++, nothing to install). Run from the top folder; builds in kit-build/win.
# The libraries' sources: DEPS=<a _deps folder from an earlier kit build> to use those instead of
# fetching them (each <name>-src inside).
# KIT_PROFILE=<pgo.profdata>: optimised with the counts of training runs (tools/kit/pgo-train.sh; they are
# of the same source code, so a profile trained on Linux serves here too).
set -e
zig=$(cd "${1:?usage: tools/build-win.sh ZIG_DIR [TARGET...]}" && pwd)
shift
here=$(pwd)
build=kit-build/win
mkdir -p "$build"
flags=
if [ -n "$KIT_PROFILE" ]; then
  KIT_PROFILE=$(cd "$(dirname "$KIT_PROFILE")" && pwd)/$(basename "$KIT_PROFILE")
  flags="-fprofile-instr-use=$KIT_PROFILE -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date"
fi
# (through the wrapper and only while building, as in tools/build-kit.sh: CMake doesn't see these flags,
# so what was built with others is cleaned)
stamp="$flags ${KIT_PROFILE:+$(sha256sum "$KIT_PROFILE" | cut -d' ' -f1)}"
for t in cc c++; do
  printf '#!/bin/sh\nexec "%s/zig" %s -target x86_64-windows-gnu $KIT_BUILD_FLAGS "$@"\n' "$zig" "$t" > "$build/zig-$t"
done
for t in ar ranlib rc; do
  printf '#!/bin/sh\nexec "%s/zig" %s "$@"\n' "$zig" "$t" > "$build/zig-$t"
done
chmod +x "$build"/zig-*
# (nothing from this Linux system: its headers and libraries are the wrong ones)
cat > "$build/toolchain.cmake" <<EOF
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER $here/$build/zig-cc)
set(CMAKE_CXX_COMPILER $here/$build/zig-c++)
set(CMAKE_AR $here/$build/zig-ar)
set(CMAKE_RANLIB $here/$build/zig-ranlib)
set(CMAKE_RC_COMPILER $here/$build/zig-rc)
set(CMAKE_FIND_ROOT_PATH $here/$build/sysroot)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
EOF
mkdir -p "$build/sysroot"
set --  "$@"
deps=
if [ -n "$DEPS" ]; then
  for n in tomlplusplus sdl2 zlib spng xxhash nlohmann_json bc7enc glad imgui lua nwii_imgui_src; do
    N=$(printf %s "$n" | tr a-z A-Z)
    [ -d "$DEPS/$n-src" ] && deps="$deps -DFETCHCONTENT_SOURCE_DIR_$N=$DEPS/$n-src"
  done
fi
cmake -S tools/kit -B "$build/cmake" -DCMAKE_TOOLCHAIN_FILE="$here/$build/toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DNWII_RUNTIME="$here/NWiiRecomp/nWiiRuntime" -DNWII_NO_TCMALLOC=ON \
  -DCMAKE_C_FLAGS=-g0 -DCMAKE_CXX_FLAGS=-g0 $deps > "$build/configure.log" 2>&1 ||
  { echo "configure failed: $build/configure.log"; exit 1; }
if [ $# -eq 0 ]; then set -- nwiiruntime; fi
[ "$(cat "$build/flags" 2>/dev/null)" = "$stamp" ] || cmake --build "$build/cmake" --target clean > /dev/null
printf '%s\n' "$stamp" > "$build/flags"
export KIT_BUILD_FLAGS="$flags"
for t in "$@"; do
  cmake --build "$build/cmake" -j"${JOBS:-16}" --target "$t"
done
