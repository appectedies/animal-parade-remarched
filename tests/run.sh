#!/bin/zsh
# run.sh <name> <seconds> <route> [env...]: the game offscreen on a fresh copy of tests/nand-user
# with that input route; output in $TMPDIR/ap-run/t_<name> (log.txt, shots). Uses your own
# settings (widescreen on) unless XDG_CONFIG_HOME is given. NAND=nand-user-old: the save before the
# phone was moved (the storage routes were made on it).
# MODS=1: with your mods (as you play); HZ=<n>: the display's rate (default 120).
T=${0:A:h}; B=$T/..
S=${TMPDIR:-/tmp}/ap-run
n=$1; t=$2; r=${3:A}; shift 3  # (the route: made absolute - the run happens in its own folder)
rm -rf $S/t_$n $S/tn_$n; mkdir -p $S/t_$n $S/tn_$n; cp -r $T/${NAND:-nand-user}/. $S/tn_$n/
cd $S/t_$n && env "$@" SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy $([ -z "$MODS" ] && echo NWII_MODS=0) NWII_FAKEVSYNC=${HZ:-120} NWII_DISPLAYHZ=${HZ:-120} NWII_NAND_DIR=$S/tn_$n NWII_INPUT_REPLAY=$r timeout $t ${AP_BIN:-$B/out-nwii/build/AnimalParade} "${AP_GAME:?set AP_GAME to the extracted disc folder (DATA)}" ${CFG:-$B/animal-parade-config.toml} > log.txt 2>&1
echo "== $n exit $?"
