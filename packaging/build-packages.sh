#!/bin/sh
set -eu
cd "$(dirname "$0")/.."

version=$(sed -n 's/^project(spider VERSION \([0-9][0-9.]*\).*/\1/p' CMakeLists.txt)
if [ -z "$version" ]; then
  echo "could not read the version from project() in CMakeLists.txt" >&2
  exit 1
fi
out="dist/$version"
targets="${*:-deb rpm windows}"
jobs="${SPIDER_JOBS:-2}"

for target in $targets; do
  case "$target" in
  deb | rpm | windows) ;;
  *)
    echo "unknown package type: $target (deb, rpm, windows)" >&2
    exit 2
    ;;
  esac
done

luakit_version=$(sed -n 's/^set(LUAKIT_RELEASE "\(.*\)")$/\1/p' cmake/LuaKit.cmake)
luakit_dir=
if [ -d "third_party/luakit-$luakit_version" ]; then
  luakit_dir="third_party/luakit-$luakit_version"
fi

container() {
  engine="${SPIDER_CONTAINER:-$(command -v podman || command -v docker || true)}"
  if [ -z "$engine" ]; then
    echo "building .deb and .rpm needs docker or podman" >&2
    exit 1
  fi
  image="$1"
  script="$2"
  cmake_args=""
  if [ -n "$luakit_dir" ]; then
    cmake_args="-DFETCHCONTENT_SOURCE_DIR_LUAKIT=/src/$luakit_dir"
  fi
  "$engine" run --rm --security-opt label=disable \
    --memory "${SPIDER_CONTAINER_MEMORY:-3g}" \
    -e SPIDER_DIST_DIR="$out" -e SPIDER_JOBS="$jobs" -e SPIDER_CMAKE_ARGS="$cmake_args" \
    -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
    -v "$PWD":/src -w /src "$image" "$script"
}

mkdir -p "$out"
for target in $targets; do
  echo "==> $target ($version)"
  case "$target" in
  deb) container "${SPIDER_DEB_IMAGE:-debian:stable}" packaging/build-deb.sh ;;
  rpm) container "${SPIDER_RPM_IMAGE:-fedora:latest}" packaging/build-rpm.sh ;;
  windows) SPIDER_DIST_DIR="$out" SPIDER_JOBS="$jobs" packaging/build-windows.sh ;;
  esac
done

echo "==> $out"
ls -l "$out"
