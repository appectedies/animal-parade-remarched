#!/bin/sh
# List references to addresses: tools/ghidra-xrefs.sh 806b3f94 [more...]
cd "$(dirname "$0")/.." || exit 1
/opt/ghidra/support/analyzeHeadless ghidra AnimalParade -process main.elf -noanalysis -readOnly \
  -scriptPath tools/ghidra_scripts -postScript APXrefs.java "$@" 2>&1 \
  | sed -n '/^INFO  APXrefs.java> == /,$p' | sed -e 's/^INFO  APXrefs.java> //' -e '/^INFO  /d' -e 's/ (GhidraScript)  $//'
