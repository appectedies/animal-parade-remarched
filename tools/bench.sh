#!/bin/zsh
# bench.sh <name> [ENV=value...] [-- prefix command...]: the long town route offscreen with a 30 s
# performance capture from 150 s (walking through town), reported by perf_capture_report.py.
# Output in $TMPDIR/ap-bench/<name>. AP_BIN=<binary> picks the build; ROUTE=<route> another route
# (<route>-route.txt, e.g. ROUTE=mine; NWII_PERFAT=<s> moves the capture). E.g. a Steam Deck stand-in:
#   tools/bench.sh standin NWII_SCALE=2 -- taskset -c 16-19
B=${0:A:h:h}; S=${TMPDIR:-/tmp}/ap-bench
name=$1; shift
envs=(); while (( $# )) && [[ $1 != -- ]]; do envs+=($1); shift; done
[[ $1 == -- ]] && shift
bin=${AP_BIN:-$B/out-nwii/build/AnimalParade}
d=$S/$name; rm -rf $d; mkdir -p $d/nand $d/cfg/nwii-animal-parade
cp -r $B/tests/nand-user/. $d/nand/; cp $B/tests/regress-settings.toml $d/cfg/nwii-animal-parade/settings.toml
cd $d && env XDG_CONFIG_HOME=$d/cfg SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy NWII_MODS=0 NWII_FAKEVSYNC=60 NWII_DISPLAYHZ=60 \
  NWII_TEXPACK=0 NWII_NAND_DIR=$d/nand NWII_INPUT_REPLAY=$B/${ROUTE:-town}-route.txt NWII_PERFAT=150 NWII_PERFSECS=30 $envs \
  "$@" timeout 200 $bin "${GAME:-$B/../Animal Parade Files/DATA}" $B/animal-parade-config.toml > log.txt 2>&1
cap=$(ls -d $d/perf-captures/[0-9]*(N) | tail -1)   # (not hitch-*: the automatic captures around a stall)
[[ -n $cap ]] && python3 $B/tools/perf_capture_report.py $cap $bin > $d/report.txt 2>&1 && sed -n 1,14p $d/report.txt || print "no capture (see $d/log.txt)"
