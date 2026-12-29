#!/bin/sh
set -eu
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends \
  build-essential cmake pkg-config ca-certificates curl file dpkg-dev \
  libsdl2-dev libsdl2-ttf-dev liblua5.4-dev libglib2.0-dev libpng-dev libx11-dev \
  libsecret-1-dev libegl-dev libgles-dev libnss3 libasound2-dev libatk1.0-dev \
  libatk-bridge2.0-dev libcups2-dev libgbm-dev libxkbcommon-dev libxcomposite-dev \
  libxdamage-dev libxrandr-dev libpango1.0-dev libdrm-dev
version="${1:-}"
build="${SPIDER_PACKAGE_BUILD:-/tmp/spider-build-deb}"
project_version=$(sed -n 's/^project(spider VERSION \([0-9][0-9.]*\).*/\1/p' CMakeLists.txt)
dist="${SPIDER_DIST_DIR:-dist/${version:-$project_version}}"
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release ${version:+-DSPIDER_PACKAGE_VERSION="$version"} \
  ${SPIDER_CMAKE_ARGS:-}
cmake --build "$build" -j "${SPIDER_JOBS:-$(nproc)}"
(cd "$build" && cpack -G DEB)
mkdir -p "$dist"
cp "$build"/*.deb "$dist/"
if [ -n "${HOST_UID:-}" ]; then
  chown "$HOST_UID:${HOST_GID:-$HOST_UID}" "$dist" "$dist"/*.deb
fi
