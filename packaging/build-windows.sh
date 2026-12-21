#!/bin/sh
set -eu
build="${SPIDER_WINDOWS_BUILD:-build-win}"
dist="${SPIDER_DIST_DIR:-dist}"
cmake -S . -B "$build" -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build "$build" -j "${SPIDER_JOBS:-$(nproc)}"
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
name="spider-$version-win64"
mkdir -p "$dist"
stage="$dist/.stage-win64"
rm -rf "$stage"
cmake --install "$build" --prefix "$stage/$name"
rm -f "$dist/$name.zip"
(cd "$stage" && zip -qr9 "../$name.zip" "$name")
rm -rf "$stage"
(cd "$build" && cpack -G NSIS -B "$PWD/cpack")
cp "$build/cpack/$name-setup.exe" "$dist/"
rm -rf "$build/cpack"
echo "$dist/$name-setup.exe"
echo "$dist/$name.zip"
