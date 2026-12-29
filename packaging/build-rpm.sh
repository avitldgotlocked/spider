#!/bin/sh
set -eu
dnf install -y gcc cmake make pkgconf-pkg-config rpm-build file \
  SDL2-devel SDL2_ttf-devel lua-devel glib2-devel libpng-devel libX11-devel \
  libsecret-devel libglvnd-devel nss alsa-lib atk cups-libs
version="${1:-}"
build="${SPIDER_PACKAGE_BUILD:-/tmp/spider-build-rpm}"
project_version=$(sed -n 's/^project(spider VERSION \([0-9][0-9.]*\).*/\1/p' CMakeLists.txt)
dist="${SPIDER_DIST_DIR:-dist/${version:-$project_version}}"
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release ${version:+-DSPIDER_PACKAGE_VERSION="$version"} \
  ${SPIDER_CMAKE_ARGS:-}
cmake --build "$build" -j "${SPIDER_JOBS:-$(nproc)}"
(cd "$build" && cpack -G RPM)
mkdir -p "$dist"
cp "$build"/*.rpm "$dist/"
if [ -n "${HOST_UID:-}" ]; then
  chown "$HOST_UID:${HOST_GID:-$HOST_UID}" "$dist" "$dist"/*.rpm
fi
