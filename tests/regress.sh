#!/bin/zsh
# regress.sh [--update] [name...]: the regression suite. Plays a set of recorded routes offscreen
# (4 at a time) and compares pictures taken at fixed points of each route (NWII_SHOTREADS: counted
# in controller reads, so the same moment every run) with the kept ones in tests/baseline.
#
#   tests/regress.sh              run everything, print PASS / FAIL per route, exit 1 on a failure
#   tests/regress.sh town race    only those routes
#   tests/regress.sh --update     keep this run's pictures as the new baseline (after a change that
#                                 is meant to look different - look at them first: they are left in
#                                 $OUT/<name>/ as PNG)
#
# A route fails when the game stopped early, a picture is missing, the log has a GL or memory
# (AddressSanitizer) error, or a picture differs from its baseline by more than its limit. Two
# runs are never identical (animation phases, the 60 fps in-between pictures), so the limit is a
# root-mean-square difference: LIMIT (0.09 of full scale) unless the route gives its own. That
# catches black or garbled screens, missing textures and menus, a route that went somewhere else -
# not small visual changes. AP_BIN=<binary> tests another build (the ASan one: allow more time
# with SLOW=3). PICS=4 EXTRA=NWII_SMOOTH=blend plays them with blended in-between pictures. Settings are fixed (tests/regress-settings.toml), saves are copies, photos go to
# the output folder: nothing of yours is touched. Needs ImageMagick.
T=${0:A:h}; B=${T:h}
OUT=${OUT:-${TMPDIR:-/tmp}/ap-regress}
BIN=${AP_BIN:-$B/out-nwii/build/AnimalParade}
GAME=${GAME:-$B/../Animal Parade Files/DATA}
LIMIT=${LIMIT:-0.09}; SLOW=${SLOW:-1}
update=0; [[ $1 == --update ]] && { update=1; shift }

# name | route | save folder | seconds | reads to picture | extra environment | own limit (or -) | "alone": played on its own
# (own limits: the race's field and the free camera's flight differ more from run to run; the new
# game's character screen hardly differs, and the wrong character is only 0.035 off)
suite=(
  "town|phone-town.txt|nand-user|105|1200,1700,2100,2450||-"
  "shop|phone-shop.txt|nand-user|105|2300,2430||-"
  "cook|kitchen-cook.txt|nand-user|115|2300,2500,2700||-"
  "shelf|shelf-book.txt|nand-user|110|2250,2400,2550||-"
  "mailbox|mailbox-mouse.txt|nand-user|118|2300,2550,2770||-"
  "map|map-mouse.txt|nand-user|105|2150,2300,2430||-"
  "save|diary-save.txt|nand-user|120|2250,2550,2790||-"
  "photo|cam-photo.txt|nand-cam|105|2150,2300,2430||-"
  "freecam|cam-free2.txt|nand-cam|110|2200,2400,2550||0.16"
  "newgame|newgame-char.txt|nand-empty|80|1680,1745,1835,1925,2015||0.02"
  "msaa|phone-town.txt|nand-user|105|1200,1700,2100,2450|NWII_MSAA=4|-"
  "race|race.txt|nand-user|330|3000,5000,7000,8200||0.16|alone"
  "beach|beach.txt|nand-beach|130|2000,2400,2800,3200||-|alone"
  "tracker|tracker.txt|nand-beach|130|3100,3500,3800||-|alone"
)

run_one() {
  local name=$1 route=$2 nand=$3 secs=$4 reads=$5 extra=$6
  local d=$OUT/$name
  rm -rf $d; mkdir -p $d/nand $d/cfg/nwii-animal-parade $d/photos
  cp -r $T/$nand/. $d/nand/
  { cat $T/regress-settings.toml; print "[photos]\nfolder = '$d/photos'" } > $d/cfg/nwii-animal-parade/settings.toml
  # (NWII_SMOOTHPICS=2: 60 pictures a second - four a tick can make a tick late with four games
  # running at once, and a late tick moves a replay off its route)
  ( cd $d && env NWII_SMOOTHPICS=${PICS:-2} ${=EXTRA} ${=extra} XDG_CONFIG_HOME=$d/cfg SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy NWII_MODS=0 \
      NWII_FAKEVSYNC=120 NWII_DISPLAYHZ=120 NWII_NAND_DIR=$d/nand NWII_INPUT_REPLAY=$T/routes/$route \
      NWII_SHOTREADS=$reads ASAN_OPTIONS=detect_leaks=0 timeout $((secs * SLOW)) $BIN "$GAME" $B/animal-parade-config.toml > log.txt 2>&1
    print $? > exit.txt )
}

check_one() {
  local name=$1 reads=$5 limit=$7 d=$OUT/$1 bad=() worst=0 r v
  [[ $limit == - ]] && limit=$LIMIT
  [[ $(<$d/exit.txt) == 124 ]] || bad+=("stopped early (exit $(<$d/exit.txt))")
  grep -q "ERROR: AddressSanitizer" $d/log.txt && bad+=("memory error")
  grep -q -i "GL error\|GL_INVALID" $d/log.txt && bad+=("GL error")
  for r in ${(s:,:)reads}; do
    if [[ ! -f $d/shot_r$r.ppm ]]; then bad+=("no picture at read $r"); continue; fi
    magick $d/shot_r$r.ppm -resize 640x $d/r$r.png && rm $d/shot_r$r.ppm
    if (( update )); then mkdir -p $T/baseline/$name && cp $d/r$r.png $T/baseline/$name/; continue; fi
    if [[ ! -f $T/baseline/$name/r$r.png ]]; then bad+=("no baseline for read $r (run --update)"); continue; fi
    v=$(magick compare -metric RMSE $d/r$r.png $T/baseline/$name/r$r.png null: 2>&1 | sed -E 's/.*\(([0-9.e-]+)\).*/\1/')
    (( v > worst )) && worst=$v
    (( v > limit )) && bad+=("read $r differs by $v (limit $limit)")
  done
  # route-specific checks
  if [[ $name == photo ]]; then   # one press: one photo, not a black one; the camera's resolution switched on and off once or twice
    local pics=($d/photos/*.png(N)) sw=$(grep -a -c '\[CAMERA\] drawing at' $d/log.txt)
    (( $#pics == 1 )) || bad+=("$#pics photos written, not 1")
    for v in $pics; do (( $(magick $v -resize 64x -format '%[fx:mean.r]' info:) > 0.1 )) || bad+=("a black photo") ; done
    (( sw <= 5 )) || bad+=("the camera's resolution switched $sw times")
  fi
  [[ $name == save ]] && { ls $d/nand/save-backups/*.sv.* >/dev/null 2>&1 || bad+=("no save backup made") }
  if (( $#bad )); then printf "FAIL %-8s %s\n" $name "${(j:; :)bad}"; return 1; fi
  (( update )) && printf "kept %-8s\n" $name || printf "PASS %-8s worst difference %.3f\n" $name $worst
}

picked=()
for row in $suite; do
  f=("${(@s:|:)row}")
  (( $# == 0 )) || (( ${@[(Ie)$f[1]]} )) && picked+=($row)
done
(( $#picked )) || { print "no such route; names: ${(j: :)${(@)suite%%|*}}"; exit 2 }
# play_rows ROW...: JOBS at a time, then the routes marked "alone" one by one (the race: a long
# route, and the beach walks: they drift off their course when other games running at once make
# their ticks late)
play_rows() {
  local row n=0 f solo=()
  for row; do
    f=("${(@s:|:)row}")
    [[ $f[8] == alone ]] && { solo+=($row); continue }
    run_one "$f[@]" &
    (( ++n % ${JOBS:-4} == 0 )) && wait
  done
  wait
  for row in $solo; do f=("${(@s:|:)row}"); run_one "$f[@]"; done
}
mkdir -p $OUT
play_rows $picked
# The game isn't repeatable to the tick (pets wander, loading times shift what the route meets),
# so a route that fails is played again, up to TRIES times in all: a real fault fails every time.
fails=0; again=()
for row in $picked; do
  f=("${(@s:|:)row}")
  if (( update )); then check_one "$f[@]" || (( ++fails )); continue; fi
  check_one "$f[@]" > $OUT/$f[1].result || again+=($row)
done
for (( try = 2; try <= ${TRIES:-3}; ++try )); do
  (( $#again )) || break
  print "playing again (try $try): ${(j: :)${(@)again%%|*}}"
  retry=($again); again=()
  play_rows $retry
  for row in $retry; do
    f=("${(@s:|:)row}")
    check_one "$f[@]" > $OUT/$f[1].result || again+=($row)
  done
done
if (( ! update )); then
  for row in $picked; do f=("${(@s:|:)row}"); cat $OUT/$f[1].result; done
  fails=$#again
fi
print "$(( $#picked - fails )) of $#picked passed; pictures and logs in $OUT"
exit $(( fails > 0 ))
