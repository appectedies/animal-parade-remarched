#!/bin/sh
# build-deck.sh: build the game for a Steam Deck (or any Linux with glibc 2.31 or newer) inside
# Valve's Steam Runtime "sniper" SDK container, into out-nwii/build-deck. Needs docker; run from
# recomp-tools/ after the usual translation (tools/regen.sh). The generated sources are shared
# with the normal build; only the build folder differs. (SDL 2.28 needs GCC 14's new C pointer
# errors downgraded to warnings.)
set -e
image=registry.gitlab.steamos.cloud/steamrt/sniper/sdk:latest
here=$(pwd)
# bc7e (the texture cache's BC7 encoder) needs the ISPC compiler, which the container lacks: its
# objects are made here first and handed in (without ispc the Deck build uses bc7enc).
bc7e_src=$(ls out-nwii/build-deck/_deps/bc7enc-src/bc7e.ispc out-nwii/build/_deps/bc7enc-src/bc7e.ispc 2>/dev/null | head -n 1)
bc7e=""
if command -v ispc > /dev/null && [ -n "$bc7e_src" ]; then
  mkdir -p out-nwii/bc7e-deck
  ispc -O2 "$bc7e_src" -o out-nwii/bc7e-deck/bc7e.o -h out-nwii/bc7e-deck/bc7e_ispc.h \
       --target=sse2,sse4,avx2 --pic --opt=fast-math --opt=disable-assertions --quiet
  bc7e="-DNWII_BC7E_PREBUILT=$here/out-nwii/bc7e-deck"
else
  echo "warning: no ispc (or no bc7enc source yet: build for the PC first): the Deck build uses bc7enc"
fi
docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$here:$here" -w "$here" "$image" sh -c '
  cmake -S out-nwii -B out-nwii/build-deck -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER=gcc-14 -DCMAKE_CXX_COMPILER=g++-14 -DNWII_PORTABLE=ON \
        -DCMAKE_C_FLAGS=-Wno-error=incompatible-pointer-types '"$bc7e $*"' > out-nwii/build-deck.log 2>&1 &&
  cmake --build out-nwii/build-deck -j"$(nproc)" >> out-nwii/build-deck.log 2>&1'
echo "built out-nwii/build-deck/AnimalParade (log: out-nwii/build-deck.log)"
