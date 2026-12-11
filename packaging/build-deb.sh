#!/bin/sh
# Builds fhi_<version>_<arch>.deb into the project folder.  Usage: packaging/build-deb.sh
set -eu

VERSION=$(cat "$(dirname "$0")/VERSION")
# Shown to anyone who inspects the package. Override: FHI_MAINTAINER="Name <mail>" packaging/build-deb.sh
MAINTAINER=${FHI_MAINTAINER:-"ForceDev <62995666+ForceDeve@users.noreply.github.com>"}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
ARCH=$(dpkg --print-architecture)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

# FHI_SYSTEM_DEFAULT=ON packaging/build-deb.sh: for a desktop where FHI is the file manager and terminal
cmake -S "$ROOT" -B "$WORK/build" -G Ninja -DFHI_PACKAGE=ON -DFHI_SYSTEM_DEFAULT="${FHI_SYSTEM_DEFAULT:-OFF}" \
      -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build "$WORK/build"
DESTDIR="$WORK/pkg" cmake --install "$WORK/build" --strip
# the program must not look for libraries in the build machine's home folder
if readelf -d "$WORK/pkg/usr/bin/FHI" | grep -q -E 'RPATH|RUNPATH'; then
  echo "error: binary still has an RPATH/RUNPATH" >&2; exit 1
fi

mkdir -p "$WORK/pkg/DEBIAN"
cat > "$WORK/pkg/DEBIAN/control" <<CONTROL
Package: fhi
Version: $VERSION
Section: utils
Priority: optional
Architecture: $ARCH
Depends: zsh, libgtk-4-1 (>= 4.8), libvte-2.91-gtk4-0 (>= 0.70), libglib2.0-0, libpango-1.0-0, libfontconfig1
Recommends: git, gvfs, gvfs-fuse, unzip, ffmpeg | ffmpegthumbnailer
Suggests: gvfs-backends, p7zip-full | 7zip, unrar, webp-pixbuf-loader
Provides: x-terminal-emulator
Maintainer: $MAINTAINER
Description: Terminal with a file list that previews what your command will do
 FHI is a GTK4 terminal that always runs zsh. Next to the terminal it shows
 the current folder and highlights the files the command you are typing
 would touch, create or delete, including what build and packaging tools
 (make, cmake, makepkg, cargo, ...) would use. Shows file-type icons, can peek
 into folders, previews what git commit and git push will include (needs git),
 shows a session card for ssh, and can be themed with simple theme files.
CONTROL

# One of the programs "x-terminal-emulator" can mean. Priority 30: after GNOME Terminal (40), before xterm (20).
cat > "$WORK/pkg/DEBIAN/postinst" <<'POSTINST'
#!/bin/sh
set -e
if [ "$1" = configure ]; then
  update-alternatives --install /usr/bin/x-terminal-emulator x-terminal-emulator /usr/bin/FHI 30
fi
POSTINST
cat > "$WORK/pkg/DEBIAN/prerm" <<'PRERM'
#!/bin/sh
set -e
if [ "$1" = remove ] || [ "$1" = deconfigure ]; then
  update-alternatives --remove x-terminal-emulator /usr/bin/FHI
fi
PRERM
chmod 755 "$WORK/pkg/DEBIAN/postinst" "$WORK/pkg/DEBIAN/prerm"

# the .deb must not be owned by the build user
fakeroot sh -c "chown -R root:root '$WORK/pkg' && dpkg-deb --build '$WORK/pkg' '$ROOT/fhi_${VERSION}_${ARCH}.deb'"
