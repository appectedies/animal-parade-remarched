#!/bin/sh
# regen.sh [config]: translate the game again (nwiirecomp) without touching unchanged files.
# nwiirecomp rewrites every output file, so even a change to one function made the build recompile
# all 53 output files (~15 minutes). This translates into a staging folder next to the output and
# copies over only files whose contents changed (rsync --checksum), so the build recompiles just
# those. Run from recomp-tools/; the log goes to nwii-recomp-last.log.
set -e
cfg=${1:-animal-parade-config.toml}
out=$(sed -n 's/^output_dir *= *"\(.*\)"/\1/p' "$cfg" | head -1)
[ -n "$out" ] || { echo "no output_dir in $cfg" >&2; exit 1; }
stage="$out.staging"
tmp_cfg=.regen-config.toml  # (here: paths in the config may be relative to its folder)
trap 'rm -f "$tmp_cfg"' EXIT
sed "s|^output_dir *=.*|output_dir = \"$stage\"|" "$cfg" > "$tmp_cfg"
mkdir -p "$stage"
./NWiiRecomp/build/nWiiRecomp/nwiirecomp "$tmp_cfg" > nwii-recomp-last.log 2>&1 || {
  tail -20 nwii-recomp-last.log >&2
  exit 1
}
# the generated sources and the runtime copy; the build folder stays as it is
# (no -t: an unchanged file must keep its time, or make rebuilds it anyway)
rsync -rlp --checksum --itemize-changes --exclude build "$stage/" "$out/" | grep -v '^\.' | sed 's/^/changed: /' || true
