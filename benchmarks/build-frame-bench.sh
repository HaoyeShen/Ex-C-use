#!/bin/bash
# Compile the same sampling & diff benchmark with legacy Swift or the native grid.
set -euo pipefail
SOURCE="$(cd "${1:?请提供源码目录}" && pwd -P)"
OUT="${2:?请提供测试程序路径}"
BUILD="$SOURCE/app/.build/release"
if [ -d "$SOURCE/app/Sources/ECUNative" ]; then
    swift build --package-path "$SOURCE/app" -c release --target ECUNative -j 6
    set -- -Xcc "-fmodule-map-file=$BUILD/ECUNative.build/module.modulemap" "$BUILD"/ECUNative.build/FrameGrid.cpp.o -lc++
else
    set --
fi
swiftc -O -parse-as-library "$SOURCE/app/Sources/ArchiveClient/FrameGate.swift" \
    "$(dirname "$0")/FrameGateBench.swift" "$@" -o "$OUT"
