#!/bin/sh
# Builds the packages inside clean containers, into dist/.
# Usage: packaging/build-docker.sh [debian|debian12|ubuntu|arch|fedora|all]   (default: all)
# Needs docker access (and cmake + ninja on the host for the source tarball).
set -eu

VERSION=$(cat "$(dirname "$0")/VERSION")
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIST="$ROOT/dist"
mkdir -p "$DIST"
TARGET=${1:-all}
UID_GID="$(id -u):$(id -g)"

run() {  # run <image> <script...>: source mounted read-only at /src, dist at /out
  docker run --rm -v "$ROOT:/src:ro" -v "$DIST:/out" -e HOME=/tmp -e UID_GID="$UID_GID" "$@"
}

deb() {  # deb <name> <image>
  echo "== $1 ($2) =="
  run "$2" sh -ec '
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    apt-get install -y -qq build-essential cmake ninja-build pkg-config fakeroot binutils \
      libgtk-4-dev libvte-2.91-gtk4-dev libfontconfig-dev >/dev/null
    cp -r /src /build && cd /build && rm -rf cmake-build-* dist
    packaging/build-deb.sh
    ARCH=$(dpkg --print-architecture)
    cp fhi_'"$VERSION"'_$ARCH.deb /out/fhi_'"$VERSION"'_'"$1"'_$ARCH.deb
    chown $UID_GID /out/*.deb'
}

arch() {
  echo "== arch =="
  "$ROOT/packaging/build-tarball.sh"
  run archlinux:latest sh -ec '
    pacman -Syu --noconfirm --needed base-devel cmake ninja gtk4 vte4 zsh fontconfig >/dev/null
    useradd -m builder
    install -d -o builder /work
    cp /src/fhi-'"$VERSION"'.tar.gz /src/packaging/PKGBUILD /work/
    chown builder /work/*
    cd /work && su builder -c "makepkg -f --noconfirm"
    cp /work/fhi-'"$VERSION"'-*.pkg.tar.zst /out/ && chown $UID_GID /out/*.pkg.tar.zst'
}

fedora() {
  echo "== fedora =="
  "$ROOT/packaging/build-tarball.sh"
  run fedora:latest sh -ec '
    dnf install -y -q rpm-build rpmdevtools gcc cmake ninja-build pkgconf-pkg-config \
      gtk4-devel vte291-gtk4-devel fontconfig-devel >/dev/null
    mkdir -p /root/rpmbuild/SOURCES
    cp /src/fhi-'"$VERSION"'.tar.gz /root/rpmbuild/SOURCES/
    rpmbuild --define "_topdir /root/rpmbuild" -ba /src/packaging/fhi.spec
    cp /root/rpmbuild/RPMS/*/*.rpm /root/rpmbuild/SRPMS/*.rpm /out/ && chown $UID_GID /out/*.rpm'
}

case "$TARGET" in
  debian) deb debian13 debian:13 ;;
  debian12) deb debian12 debian:12 ;;
  ubuntu) deb ubuntu2404 ubuntu:24.04 ;;
  arch) arch ;;
  fedora) fedora ;;
  all) deb debian12 debian:12; deb debian13 debian:13; deb ubuntu2404 ubuntu:24.04; arch; fedora ;;
  *) echo "usage: $0 [debian|debian12|ubuntu|arch|fedora|all]" >&2; exit 1 ;;
esac
ls -l "$DIST"
