#!/bin/sh
# window-icon.sh: writes the game window's icon into the runtime (nWiiRuntime/src/ui/window_icon.h)
# from tools/release/icon.png. Run it from the repository's top folder after changing the picture;
# needs ImageMagick.
set -e
out=NWiiRecomp/nWiiRuntime/src/ui/window_icon.h
{
  echo "// The window's icon, a 128x128 PNG (made from tools/release/icon.png by tools/window-icon.sh)"
  echo "#pragma once"
  echo "static const unsigned char kWindowIconPng[] = {"
  magick tools/release/icon.png -resize 128x128 -strip -define png:exclude-chunks=date,time png32:- |
    od -An -v -tu1 | sed 's/^ *//; s/  */,/g; s/$/,/'
  echo "};"
} > "$out"
