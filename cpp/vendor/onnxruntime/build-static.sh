#!/bin/bash
# Build the macOS arm64 archive from the pinned source. Requires Apple CLT, CMake 3.31,
# Ninja and a build-time Python 3 with packaging, numpy and flatbuffers.
set -euo pipefail
DEST="$(cd "$(dirname "$0")" && pwd)"
VERSION=1.23.2
ARCHIVE="libonnxruntime-$VERSION-macos-arm64.a"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/ecu-ort.XXXXXXXX")"
trap 'rm -rf "$WORK"' EXIT
cd "$WORK"
curl -fsSL --retry 3 --retry-all-errors \
  "https://codeload.github.com/microsoft/onnxruntime/tar.gz/refs/tags/v$VERSION" -o runtime.tar.gz
echo '99bcf964ce4e869d823c99b2294562a9050cbfa8e76ec81c8683cb3c7e19c2b4  runtime.tar.gz' | shasum -a 256 -c -
tar -xzf runtime.tar.gz
export CMAKE_TLS_VERIFY=ON
cmake -G Ninja -S "onnxruntime-$VERSION/cmake" -B static-build \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_BUILD_TYPE=Release \
  -Donnxruntime_BUILD_UNIT_TESTS=OFF -Donnxruntime_BUILD_SHARED_LIB=OFF -Donnxruntime_ENABLE_PYTHON=OFF \
  -Donnxruntime_USE_COREML=OFF -Donnxruntime_BUILD_APPLE_FRAMEWORK=OFF -Donnxruntime_DISABLE_RTTI=OFF \
  -Donnxruntime_USE_FULL_PROTOBUF=OFF -Donnxruntime_ENABLE_LTO=OFF -Donnxruntime_ENABLE_CPUINFO=ON \
  -Donnxruntime_USE_XNNPACK=OFF
ninja -C static-build -j "${JOBS:-6}" onnxruntime_session onnxruntime_optimizer onnxruntime_providers \
  onnxruntime_util onnxruntime_framework onnxruntime_lora onnxruntime_graph onnxruntime_mlas \
  onnxruntime_common onnxruntime_flatbuffers re2 cpuinfo
for header in "$DEST"/onnxruntime_*.h; do
  cmp "$header" "onnxruntime-$VERSION/include/onnxruntime/core/session/$(basename "$header")"
done
cd static-build
find . -name '*.a' -type f | LC_ALL=C sort > libraries.txt
/usr/bin/libtool -static -no_warning_for_no_symbols -filelist libraries.txt -o "../$ARCHIVE"
lipo "../$ARCHIVE" -verify_arch arm64
cp "../$ARCHIVE" "$DEST/$ARCHIVE"
shasum -a 256 "$DEST/$ARCHIVE"
