#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build

# Match ArchiveApp and Info.plist instead of silently requiring the build SDK.
FLAGS=(-std=c++20 -O3 -Wall -Wextra -Werror -mmacosx-version-min=14.0 -Iinclude -isystem vendor)
FRAMEWORKS=(-framework CoreFoundation -framework CoreGraphics -framework ImageIO -framework Security -framework Foundation)

# Keep library validation enabled for this ad-hoc hardened app. No dlopen or Python dependency.
ORT=vendor/onnxruntime/libonnxruntime-1.23.2-macos-arm64.a
if [[ ! -f "$ORT" ]]; then
  echo "缺少语音静态库，请执行 cpp/vendor/onnxruntime/build-static.sh 后重试。" >&2
  exit 1
fi
../app/scripts/stage-speech-runtime.sh build

# 每个构建进程用独立目录运行测试，避免借用桌面应用的控制地址。
TEST_HOME="$(mktemp -d /tmp/ecu-cpp.XXXXXXXX)"
trap 'rm -rf "$TEST_HOME"' EXIT
run_test() {
  env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$TEST_HOME" CFFIXED_USER_HOME="$TEST_HOME" "$@"
}

# Compile the common modules once so tests and the actual hub use the same objects.
COMMON=()
for name in fast json crypto commands safety notes planner point cli speech onnx ws hub mcp; do
  clang++ "${FLAGS[@]}" -c "src/ecu_$name.cpp" -o "build/ecu_$name.o"
  COMMON+=("build/ecu_$name.o")
done
for name in http live; do
  clang++ "${FLAGS[@]}" -fobjc-arc -c "src/ecu_$name.mm" -o "build/ecu_$name.o"
  COMMON+=("build/ecu_$name.o")
done

for name in fast json commands hub_mcp planner speech; do
  case "$name" in
    fast) OBJS=(build/ecu_fast.o) ;;
    json) OBJS=(build/ecu_json.o) ;;
    commands) OBJS=(build/ecu_json.o build/ecu_commands.o) ;;
    speech) OBJS=(build/ecu_{json,cli,speech,onnx,http}.o "$ORT") ;;
    *) OBJS=("${COMMON[@]}" "$ORT") ;;
  esac
  clang++ "${FLAGS[@]}" "tests/test_ecu_$name.cpp" "${OBJS[@]}" "${FRAMEWORKS[@]}" -o "build/test_ecu_$name"
  run_test "./build/test_ecu_$name"
done
clang++ "${FLAGS[@]}" src/main_connect.cpp src/ecu_connect.cpp src/ecu_connect_formats.cpp \
  src/ecu_profile.cpp build/ecu_json.o -framework CoreFoundation -o build/ecu-connect
run_test ./build/ecu-connect --rehearse

clang++ "${FLAGS[@]}" "${COMMON[@]}" src/main_hub.cpp "$ORT" "${FRAMEWORKS[@]}" -Wl,-dead_strip -o build/ecu-hub
clang++ "${FLAGS[@]}" build/ecu_{fast,json,crypto,ws,mcp}.o src/main_mcp.cpp "${FRAMEWORKS[@]}" -o build/ecu-mcp

echo "已构建 ecu-hub、ecu-mcp 和 ecu-connect。"
