#!/bin/bash
# tools/kit/pgo-train.sh ZIG_DIR [KIT_DIR]: the prebuilt kit with profile-guided optimisation (PGO).
# Builds an instrumented kit, builds the game against it (tools/setup.py, with Zig), plays the
# training routes offscreen, merges the counts, then builds KIT_DIR (default kit/) optimised with
# them; the profile goes in the kit, so players' machines compile the game's code with it too. The
# translated code is the same for every copy of the game, so one profile fits everyone's.
#
# Needs: docker (as tools/build-kit.sh), the LLVM release Zig's Clang is built from (llvm-profdata
# and the profiling runtime, compiler-rt: LLVM_DIR, default /usr/lib/llvm22), and recorded routes:
#   GAME=DIR        the extracted game (the folder holding files/ and sys/)
#   ROUTES=DIR      a folder with tests/regress.sh, tests/nand-user/ (saves) and town-route.txt;
#                   mine-route.txt too, if there is one (played with blended in-between pictures as well)
#                   (default: this folder; the saves aren't part of the repository: record your own)
#   PACK=DIR        a texture pack to train with as well (default: Dolphin's RBIEE9 one, if any)
#   STANDIN_CPUS=   the cores of the Steam Deck stand-in run (default 16-19; empty skips it)
#   RECOMPILER=     the recompiler (default kit-build/cmake/nWiiRecomp/nwiirecomp, else bin/nwiirecomp)
# Everything goes in kit-build/pgo/ (move it away before running again). About an hour. The profile
# stays as kit-build/pgo.profdata (with the commit it was trained at): tools/make-release.sh uses it.
set -e
usage="usage: GAME=DIR tools/kit/pgo-train.sh ZIG_DIR [KIT_DIR]"
zig=$(cd "${1:?$usage}" && pwd)
kit=${2:-kit}
game=$(cd "${GAME:?$usage}" && pwd)
routes=$(cd "${ROUTES:-.}" && pwd)
llvm=${LLVM_DIR:-/usr/lib/llvm22}
pack=${PACK-$HOME/.local/share/dolphin-emu/Load/Textures/RBIEE9}
cpus=${STANDIN_CPUS-16-19}
here=$(pwd)
W=$here/kit-build/pgo
recompiler=${RECOMPILER:-kit-build/cmake/nWiiRecomp/nwiirecomp}
[ -x "$recompiler" ] || recompiler=bin/nwiirecomp
recompiler=$(cd "$(dirname "$recompiler")" && pwd)/$(basename "$recompiler")

fail() { echo "$*" >&2; exit 1; }
[ ! -e "$W" ] || fail "$W exists: move it away first"
[ ! -e "$kit" ] || fail "$kit exists: move it away first"
for f in tests/regress.sh tests/nand-user town-route.txt; do [ -e "$routes/$f" ] || fail "$routes/$f is missing (ROUTES=)"; done
[ -x "$recompiler" ] || fail "no recompiler (RECOMPILER=)"
# the profile format changes between LLVM versions: the tools must be Zig's own Clang's
zver=$("$zig/zig" cc --version | grep -o 'clang version [0-9.]*' | cut -d' ' -f3)
lver=$("$llvm/bin/llvm-profdata" --version 2>/dev/null | grep -o 'LLVM version [0-9.]*' | cut -d' ' -f3)
[ -n "$lver" ] && [ "${zver%%.*}" = "${lver%%.*}" ] || fail "Zig's Clang is $zver but $llvm has LLVM ${lver:-nothing}: set LLVM_DIR to LLVM ${zver%%.*}"
rt=$(ls "$llvm"/lib/clang/*/lib/linux/libclang_rt.profile-x86_64.a 2>/dev/null | head -1)
[ -n "$rt" ] || fail "no libclang_rt.profile-x86_64.a under $llvm (install compiler-rt ${zver%%.*})"
glibc=$(ldd --version | head -1 | grep -o '[0-9]*\.[0-9]*$')
mkdir -p "$W/prof"

echo "== 1. the instrumented kit"
KIT_INSTRUMENT=1 sh tools/build-kit.sh "$zig" "$W/kit-gen"

echo "== 2. the instrumented game"
# Zig compiles, counting the game's code; the link is for this system's glibc, with LLVM's profiling
# runtime, which writes the counts when the game ends
cat > "$W/zig-train" <<EOF
#!/bin/bash
for a in "\$@"; do [[ \$a == -c ]] && exec "$zig/zig" "\$@" -Xclang -fprofile-instrument=clang; done
args=(); for a in "\$@"; do [[ \$a == x86_64-linux-gnu.2.31 ]] && a=x86_64-linux-gnu.$glibc; args+=("\$a"); done
exec "$zig/zig" "\${args[@]}" -Wl,-u,__llvm_profile_runtime "$rt"
EOF
chmod +x "$W/zig-train"
python3 tools/setup.py --work="$W/game-build" --kit="$W/kit-gen" --zig="$W/zig-train" --recompiler="$recompiler" "$game"
bin=$W/game-build/out-nwii/build-kit/AnimalParade
cfg=$W/game-build/game-config.toml

echo "== 3. training (the regression routes, then the town route${cpus:+, also on CPUs $cpus at twice the resolution})"
export LLVM_PROFILE_FILE="$W/prof/ap-%8m.profraw"   # (merged as they go: 8 files)
( cd "$routes" && AP_BIN="$bin" GAME="$game" SLOW=2 TRIES=1 OUT="$W/regress" zsh tests/regress.sh > "$W/regress.txt" 2>&1 ) || true
town() {  # town NAME [prefix command...]: the long town route once (ROUTE=mine: the mine district's)
  local name=$1; shift
  local d=$W/$name
  mkdir -p "$d/nand" "$d/cfg/nwii-animal-parade"
  cp -r "$routes/tests/nand-user/." "$d/nand/"
  cp "$routes/tests/regress-settings.toml" "$d/cfg/nwii-animal-parade/settings.toml" 2>/dev/null || true
  local texpack=NWII_TEXPACK=0
  [ -n "$pack" ] && [ -d "$pack" ] && texpack=NWII_TEXPACK=$pack
  ( cd "$d" && env XDG_CONFIG_HOME="$d/cfg" SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy NWII_MODS=0 \
      NWII_FAKEVSYNC=120 NWII_DISPLAYHZ=120 NWII_NAND_DIR="$d/nand" NWII_INPUT_REPLAY="$routes/${ROUTE:-town}-route.txt" \
      "$texpack" "$@" timeout 420 "$bin" "$game" "$cfg" > log.txt 2>&1 ) || true
}
town town env &
[ -n "$cpus" ] && town standin env NWII_SCALE=2 taskset -c "$cpus" &
wait
if [ -e "$routes/mine-route.txt" ]; then
  ROUTE=mine town mine env &
  ROUTE=mine town mineblend env NWII_SMOOTH=blend NWII_SMOOTHPICS=4 &
  wait
fi
ls "$W"/prof/*.profraw > /dev/null 2>&1 || fail "the training runs wrote no counts (see $W/regress.txt, $W/town/log.txt)"

echo "== 4. merging"
"$llvm/bin/llvm-profdata" merge -o kit-build/pgo.profdata "$W"/prof/*.profraw
"$llvm/bin/llvm-profdata" show kit-build/pgo.profdata | head -4
git rev-parse HEAD > kit-build/pgo.profdata.commit 2>/dev/null || rm -f kit-build/pgo.profdata.commit   # (make-release.sh: is it current?)

echo "== 5. the optimised kit"
KIT_PROFILE=kit-build/pgo.profdata sh tools/build-kit.sh "$zig" "$kit"
echo "done: $kit (logs and training runs in $W)"
