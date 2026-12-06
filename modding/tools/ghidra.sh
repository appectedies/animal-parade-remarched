#!/bin/sh
# Decompile functions from the local Ghidra project: tools/ghidra.sh 8020bd38 [more addresses...]
# The project (ghidra/) is made by the setup in README "Ghidra"; it contains game code, keep it local.
cd "$(dirname "$0")/.." || exit 1
/opt/ghidra/support/analyzeHeadless ghidra AnimalParade -process main.elf -noanalysis -readOnly \
  -scriptPath tools/ghidra_scripts -postScript APDecompile.java "$@" 2>&1 \
  | sed -n '/^INFO  APDecompile.java> == /,$p' | sed -e 's/^INFO  APDecompile.java> //' -e '/^INFO  /d'
