#!/bin/zsh
# pgo-train.sh [pc] [deck]: renew the profile the optimised builds use (profile-guided
# optimisation), for the PC build, the Steam Deck build or both (default both). Run from
# recomp-tools/ after big changes to the runtime or the recompiler; about half an hour a build.
#
# For each: an instrumented build (NWII_PGO=gen), the training runs offscreen - the regression
# suite's routes (menus, camera, race, anti-aliasing), the long town route and the mine district route with the HD texture pack
# if there is one, and the same on four slow cores at twice the resolution (a Steam Deck stand-in:
# CPUs 16-19, this PC's efficiency cores; STANDIN_CPUS= sets others, empty skips) - then the
# optimised build (NWII_PGO=use). The counts are written when a run is stopped by its timeout.
set -e
B=${0:A:h:h}; cd $B
S=${TMPDIR:-/tmp}/ap-pgo; mkdir -p $S
GAME=${GAME:-$B/../Animal Parade Files/DATA}
PACK=$HOME/.local/share/dolphin-emu/Load/Textures/RBIEE9
CPUS=${STANDIN_CPUS-16-19}
(( $# )) || set -- pc deck

town() {  # town <name> <binary> [prefix command...]: the long town route once (ROUTE=mine: the mine district's)
  local name=$1 bin=$2; shift 2
  local d=$S/$name; rm -rf $d; mkdir -p $d/nand $d/cfg/nwii-animal-parade
  cp -r tests/nand-user/. $d/nand/; cp tests/regress-settings.toml $d/cfg/nwii-animal-parade/settings.toml
  ( cd $d && env XDG_CONFIG_HOME=$d/cfg SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy NWII_MODS=0 NWII_FAKEVSYNC=120 \
      NWII_DISPLAYHZ=120 NWII_NAND_DIR=$d/nand NWII_INPUT_REPLAY=$B/${ROUTE:-town}-route.txt ${PACK_ENV:-NWII_TEXPACK=0} \
      "$@" timeout 420 $bin "$GAME" $B/animal-parade-config.toml > log.txt 2>&1 || true )
}

train() {  # train <binary>
  local bin=$1
  print "  training: the regression routes"
  AP_BIN=$bin SLOW=2 TRIES=1 OUT=$S/reg tests/regress.sh > $S/regress.txt 2>&1 || true
  [[ -d $PACK ]] && PACK_ENV=NWII_TEXPACK=$PACK || PACK_ENV=NWII_TEXPACK=0
  print "  training: the town and mine district routes${CPUS:+, and on CPUs $CPUS at twice the resolution}"
  town town $bin env &
  ROUTE=mine town mine $bin env &
  wait  # (the blended in-between pictures' own code, at four pictures a tick)
  ROUTE=mine town mineblend $bin env NWII_SMOOTH=blend NWII_SMOOTHPICS=4 &
  [[ -n $CPUS ]] && town standin $bin env NWII_SCALE=2 taskset -c $CPUS &
  wait
}

for which in "$@"; do
  case $which in
  pc)
    print "PC: instrumented build"
    cmake -S out-nwii -B out-nwii/build -DNWII_PGO=gen > $S/pc-gen.log 2>&1
    cmake --build out-nwii/build -j$(nproc) >> $S/pc-gen.log 2>&1
    rm -rf out-nwii/build/pgo
    train $B/out-nwii/build/AnimalParade
    print "PC: optimised build ($(ls out-nwii/build/pgo | wc -l) count files)"
    cmake -S out-nwii -B out-nwii/build -DNWII_PGO=use > $S/pc-use.log 2>&1
    cmake --build out-nwii/build -j$(nproc) >> $S/pc-use.log 2>&1 ;;
  deck)
    print "Deck: instrumented build"
    sh tools/build-deck.sh -DNWII_PGO=gen > /dev/null
    rm -rf out-nwii/build-deck/pgo
    train $B/out-nwii/build-deck/AnimalParade
    print "Deck: optimised build ($(ls out-nwii/build-deck/pgo | wc -l) count files)"
    sh tools/build-deck.sh -DNWII_PGO=use > /dev/null ;;
  *) print "pgo-train.sh [pc] [deck]"; exit 2 ;;
  esac
done
print "done (logs in $S)"
