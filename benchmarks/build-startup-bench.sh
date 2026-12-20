#!/bin/bash
# Link the shipped startup logic into a local measurement executable.
set -euo pipefail
SOURCE="$(cd "${1:?Pass the source directory}" && pwd -P)"
OUT="${2:?Pass the benchmark executable path}"
BUILD="$SOURCE/app/.build/release"
if [ ! -d "$BUILD/Modules" ] || { [ -d "$SOURCE/app/Sources/ECUNative" ] && [ ! -f "$BUILD/ECUNative.build/module.modulemap" ]; }; then
    swift build --package-path "$SOURCE/app" -c release --product ecu-client -j 6
fi
# ArchiveCore now imports the C interface to the C++20 geometry code.
# Keep comparisons against older releases usable too.
if [ -f "$BUILD/ECUNative.build/module.modulemap" ]; then
    set -- -Xcc "-fmodule-map-file=$BUILD/ECUNative.build/module.modulemap" "$BUILD"/ECUNative.build/*.cpp.o -lc++
else
    set --
fi
swiftc -O -parse-as-library -I "$BUILD/Modules" \
    "$SOURCE/app/Sources/ArchiveClient/BrainProcess.swift" \
    "$(dirname "$0")/BrainStartupBench.swift" "$BUILD"/ArchiveCore.build/*.swift.o "$@" -o "$OUT"
