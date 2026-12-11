#!/bin/sh
# Builds the packages inside clean containers, into dist/.
# Usage: packaging/build-docker.sh [debian|debian12|ubuntu|arch|fedora|all]   (default: all)
# What the containers install (about 1 GB) goes to /tmp, which is memory on most systems, instead of
# docker's folder on the system drive, and is deleted after each package. Elsewhere: FHI_BUILD_DIR=/some/folder
# Needs docker access (and cmake + ninja on the host for the source tarball).
set -eu

VERSION=$(cat "$(dirname "$0")/VERSION")
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIST="$ROOT/dist"
mkdir -p "$DIST"
TARGET=${1:-all}
UID_GID="$(id -u):$(id -g)"

ROOTFS=
cleanup() {   # the files belong to the container's root, so a container has to delete them
  [ -n "$ROOTFS" ] || return 0
  docker run --rm -v "$ROOTFS:/rootfs" "$IMAGE" sh -c 'rm -rf /rootfs/*' || true
  rmdir "$ROOTFS" || true
  ROOTFS=
}
trap cleanup EXIT
trap 'exit 1' INT TERM

run() {  # run <image> <script...>: source mounted read-only at /src, dist at /out
  IMAGE=$1
  ROOTFS=$(mktemp -d "${FHI_BUILD_DIR:-/tmp}/fhi-build.XXXXXX")
  # everything that installing packages writes to, so that it ends up in there
  docker run --rm -v "$ROOTFS:/rootfs" "$IMAGE" sh -c 'cp -a /usr /var /etc /rootfs/ && mkdir -m 1777 /rootfs/tmp'
  docker run --rm -v "$ROOTFS/usr:/usr" -v "$ROOTFS/var:/var" -v "$ROOTFS/etc:/etc" -v "$ROOTFS/tmp:/tmp" \
    -v "$ROOT:/src:ro" -v "$DIST:/out" -e HOME=/tmp -e UID_GID="$UID_GID" "$@"
  cleanup
}

deb() {  # deb <name> <image>
  echo "== $1 ($2) =="
  run "$2" sh -ec '
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    apt-get install -y -qq --no-install-recommends build-essential cmake ninja-build pkg-config fakeroot binutils \
      libgtk-4-dev libvte-2.91-gtk4-dev libfontconfig-dev >/dev/null
    apt-get clean
    mkdir /tmp/build && cd /tmp/build
    tar -C /src --exclude=./.git --exclude=./dist --exclude="./cmake-build-*" --exclude="./*.deb" \
      --exclude="./*.tar.*" -cf - . | tar -xf -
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
    pacman -Scc --noconfirm >/dev/null
    useradd -m builder
    install -d -o builder /tmp/work
    cp /src/fhi-'"$VERSION"'.tar.gz /src/packaging/PKGBUILD /tmp/work/
    chown builder /tmp/work/*
    cd /tmp/work && su builder -c "makepkg -f --noconfirm"
    cp /tmp/work/fhi-'"$VERSION"'-*.pkg.tar.zst /out/ && chown $UID_GID /out/*.pkg.tar.zst'
}

fedora() {
  echo "== fedora =="
  "$ROOT/packaging/build-tarball.sh"
  run fedora:latest sh -ec '
    dnf install -y -q --setopt=install_weak_deps=False rpm-build rpmdevtools gcc cmake ninja-build pkgconf-pkg-config \
      gtk4-devel vte291-gtk4-devel fontconfig-devel >/dev/null
    mkdir -p /tmp/rpmbuild/SOURCES
    cp /src/fhi-'"$VERSION"'.tar.gz /tmp/rpmbuild/SOURCES/
    rpmbuild --define "_topdir /tmp/rpmbuild" -ba /src/packaging/fhi.spec
    cp /tmp/rpmbuild/RPMS/*/*.rpm /tmp/rpmbuild/SRPMS/*.rpm /out/ && chown $UID_GID /out/*.rpm'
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
