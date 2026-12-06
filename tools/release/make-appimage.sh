#!/bin/sh
# make-appimage.sh RELEASE_DIR RUNTIME: packs a release folder (tools/make-release.sh makes it) as a
# type-2 AppImage beside it, RELEASE_DIR.AppImage. RUNTIME is the AppImage type-2 runtime
# (runtime-x86_64 from https://github.com/AppImage/type2-runtime/releases). Needs mksquashfs
# (squashfs-tools) and rsvg-convert (for the icon). Run from the repository's top folder.
#
# The AppImage holds the same folder as the tarball, plus AppRun (the launcher program), a .desktop
# file and the icon. RecompLauncher unpacks it and starts AppRun; run by hand, it mounts read-only,
# so the launcher program keeps everything it makes in ~/.local/share/animal-parade-remarched.
set -e
usage="usage: tools/release/make-appimage.sh RELEASE_DIR RUNTIME"
rel=$(cd "${1:?$usage}" && pwd)
runtime=${2:?$usage}
[ -f "$runtime" ] || { echo "$runtime doesn't exist"; exit 1; }
command -v mksquashfs > /dev/null || { echo "mksquashfs is needed (squashfs-tools)"; exit 1; }
command -v rsvg-convert > /dev/null || { echo "rsvg-convert is needed (librsvg)"; exit 1; }
[ -x "$rel/animal-parade-remarched" ] || { echo "$rel isn't a release folder"; exit 1; }
out=$rel.AppImage
appdir=$rel.AppDir
for f in "$out" "$appdir"; do [ ! -e "$f" ] || { echo "$f exists: move it away first"; exit 1; }; done

# the AppDir: the release folder (hard links, so nothing is copied) and the AppImage's own files
cp -al "$rel" "$appdir"
ln -s animal-parade-remarched "$appdir/AppRun"
cp tools/release/animal-parade-remarched.desktop "$appdir/"
rsvg-convert -w 256 -h 256 tools/release/icon.svg -o "$appdir/animal-parade-remarched.png"
ln -s animal-parade-remarched.png "$appdir/.DirIcon"

mksquashfs "$appdir" "$out.squashfs" -root-owned -noappend -comp zstd -quiet
cat "$runtime" "$out.squashfs" > "$out"
rm "$out.squashfs"
chmod +x "$out"
ls -l "$out"
echo "(the AppDir $appdir can be deleted)"
