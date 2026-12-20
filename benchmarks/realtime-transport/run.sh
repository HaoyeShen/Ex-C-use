#!/bin/bash
# 默认运行 1024 × 664 的本机视频与数据通道回环实验。
set -euo pipefail
umask 077
base="$(cd "$(dirname "$0")" && pwd -P)"
native="$base/../../app/Sources/ECUNative"
out="${ECU_LAB_OUTPUT:-${TMPDIR:-/tmp}/ecu-realtime-transport}"
mkdir -p "$out"
out="$(cd "$out" && pwd -P)"
tmp="$(mktemp -d /tmp/ecu-rtc-lab.XXXXXXXX)"
cleanup_rtc_lab() {
    if [[ -d "$tmp" && "$tmp" == /tmp/ecu-rtc-lab.???????? ]]; then
        /bin/rm -rf -- "$tmp"
    fi
}
trap cleanup_rtc_lab EXIT
mkdir "$tmp/home"
archive="${WEBRTC_ZIP:-}"
if [[ -z "$archive" ]]; then
    archive="$tmp/m159.zip"
    echo "正在获取公开的 WebRTC M159，约 46 MB。"
    /usr/bin/curl --fail --show-error --location --silent --proto '=https' --proto-redir '=https' --retry 2 \
        'https://github.com/stasel/WebRTC/releases/download/159.0.0/WebRTC-M159.xcframework.zip' -o "$archive"
fi
digest="$(/usr/bin/shasum -a 256 "$archive" | /usr/bin/awk '{print $1}')"
if [[ "$digest" != 34c3be7fbb40818e1f56215d58998811771692c8324d4583a1237ecc6fbaffa7 ]]; then
    echo "WebRTC 归档校验失败，未解压或执行。" >&2
    exit 2
fi
/usr/bin/ditto -x -k "$archive" "$tmp/lib"
F="$tmp/lib/WebRTC.xcframework/macos-x86_64_arm64"
[[ -d "$F/WebRTC.framework" ]] || { echo "未找到 macOS 版框架。" >&2; exit 2; }
options=(-std=c++20 -fobjc-arc -O2 -Wall -Wextra -Werror -Wno-unused-parameter)
case "${LAB_SIZE:-1024x664}" in
    1024x664) ;;
    1280x720) options+=(-DLAB_720P) ;;
    1280x800)
        options+=(-DLAB_800P)
        case "${LAB_PROFILE:-auto32}" in
            auto32) options+=(-DLAB_LEVEL32) ;;
            baseline32) options+=(-DLAB_LEVEL32 -DLAB_BASELINE) ;;
            default31) echo "本轮故意使用较低等级，用于复现失败。预期返回非零状态。" ;;
            *) echo "请使用 auto32、baseline32 或 default31。" >&2; exit 2 ;;
        esac ;;
    *) echo "支持 1024x664、1280x720 或 1280x800。" >&2; exit 2 ;;
esac
case "${LAB_CHANNEL:-negotiated}" in
    negotiated) ;;
    inband) options+=(-DLAB_IN_BAND) ;;
    *) echo "通道模式可选 negotiated 或 inband。" >&2; exit 2 ;;
esac
/usr/bin/clang++ "${options[@]}" -I "$native/include" -F "$F" -framework Foundation \
    -framework CoreGraphics -framework CoreVideo -framework WebRTC \
    -Wl,-rpath,"$F" "$base/loop.mm" "$native/Geometry.cpp" -o "$tmp/loop"
run="$(mktemp -d "$out/rtc.XXXXXXXX")"
cd "$run"
/usr/bin/env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$tmp/home" CFFIXED_USER_HOME="$tmp/home" TMPDIR="$tmp" LANG=en_US.UTF-8 \
    LAB_GPT_LIVE_OFFER="${LAB_GPT_LIVE_OFFER:-0}" \
    "$tmp/loop" 2>&1 | /usr/bin/tee summary.txt
echo "本轮结果已写入 $run"
