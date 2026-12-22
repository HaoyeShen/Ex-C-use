#!/bin/bash
# 独立编译原生版，只在输出目录内创建应用。无需历史安装包。
set -euo pipefail
if [[ $# -gt 1 || "$(uname -m)" != arm64 ]]; then
  echo "请在 Apple Silicon Mac 上执行本脚本，可传入一个输出目录。" >&2
  exit 64
fi
ROOT="$(cd "$(dirname "$0")/../.." && pwd -P)"
OUT="${1:-$ROOT/dist}"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd -P)"
# Foundation 在校验安装副本时将系统临时目录规范化为 /tmp 或 /var。
case "$OUT" in
  /private/tmp|/private/tmp/*|/private/var|/private/var/*) OUT="${OUT#/private}" ;;
esac
FINAL="$OUT/Ex C-use.app"
if [[ -e "$FINAL" || -L "$FINAL" || "$OUT" == /Applications ]]; then
  echo "请使用不含 Ex C-use.app 的构建目录，安装请通过预览窗口完成。" >&2
  exit 1
fi
cd "$ROOT"
./cpp/build.sh
WEBRTC_ON="${EX_C_USE_WEBRTC:-0}"
if [[ "$WEBRTC_ON" == "1" ]]; then
  ./app/scripts/test.sh --scratch-path .build/webrtc -j "${JOBS:-6}"
  (
    cd app
    # SwiftPM 在一次调用中只构建最后一个 --product。两个目标共用编译缓存。
    for product in ArchiveApp ecu-client; do
      EX_C_USE_WEBRTC=1 swift build -c release --scratch-path .build/webrtc-release -j "${JOBS:-6}" \
        --product "$product" \
        -Xswiftc -file-prefix-map -Xswiftc "$PWD=Archive" \
        -Xswiftc -debug-prefix-map -Xswiftc "$PWD=Archive"
    done
  )
  SWIFT_BIN="app/.build/webrtc-release/release"
else
  ./app/scripts/test.sh -j "${JOBS:-6}"
  (
    cd app
    swift build -c release -j "${JOBS:-6}" --product ArchiveApp \
      -Xswiftc -file-prefix-map -Xswiftc "$PWD=Archive" \
      -Xswiftc -debug-prefix-map -Xswiftc "$PWD=Archive"
  )
  SWIFT_BIN="app/.build/release"
fi

STAGE="$(mktemp -d "$OUT/.ecu-native.XXXXXXXX")"
trap 'rm -rf "$STAGE"' EXIT
APP="$STAGE/Ex C-use.app"
BIN="$APP/Contents/MacOS"
RES="$APP/Contents/Resources"
mkdir -p "$BIN" "$RES"
cp "$SWIFT_BIN/ArchiveApp" "$BIN/Ex C-use"
cp cpp/build/ecu-{hub,mcp,connect} "$BIN/"
/usr/bin/strip -S "$BIN/Ex C-use" "$BIN"/ecu-{hub,mcp,connect}
if [[ "$WEBRTC_ON" == "1" ]]; then
  cp "$SWIFT_BIN/ecu-client" "$BIN/ecu-client"
  /usr/bin/strip -S "$BIN/ecu-client"
  mkdir -p "$APP/Contents/Frameworks"
  /usr/bin/ditto "app/.tools/WebRTC.xcframework/macos-x86_64_arm64/WebRTC.framework" "$APP/Contents/Frameworks/WebRTC.framework"
  for target in "$BIN/Ex C-use" "$BIN/ecu-client"; do
    /usr/bin/otool -l "$target" | grep -F '@executable_path/../Frameworks' >/dev/null || \
      /usr/bin/install_name_tool -add_rpath '@executable_path/../Frameworks' "$target"
  done
fi
cp app/Resources/Archive-Info.plist "$APP/Contents/Info.plist"
/usr/bin/plutil -lint "$APP/Contents/Info.plist"
printf 'APPL????' > "$APP/Contents/PkgInfo"
cp LICENSE "$RES/LICENSE.txt"
cp app/Resources/model_picks.json "$RES/"
mkdir -p "$RES/Skills/ex-c-use/agents"
cp app/Resources/Skills/ex-c-use/SKILL.md "$RES/Skills/ex-c-use/"
cp app/Resources/Skills/ex-c-use/agents/openai.yaml "$RES/Skills/ex-c-use/agents/"
./app/scripts/stage-speech-runtime.sh "$APP/Contents"

# 图标从应用本身绘制，不需要下载资源。
"$SWIFT_BIN/ArchiveApp" --icon "$STAGE/icon.png"
ICON="$STAGE/AppIcon.iconset"
mkdir -p "$ICON"
for n in 16 32 128 256 512; do
  /usr/bin/sips -z "$n" "$n" "$STAGE/icon.png" --out "$ICON/icon_${n}x${n}.png" >/dev/null
  double=$((2*n))
  /usr/bin/sips -z "$double" "$double" "$STAGE/icon.png" --out "$ICON/icon_${n}x${n}@2x.png" >/dev/null
done
/usr/bin/iconutil -c icns "$ICON" -o "$RES/AppIcon.icns"
if [[ -e "$RES/brain" || -n "$(find "$APP" \( -iname '*.py' -o -iname '*.pyc' -o -iname '*python*' \) -print -quit)" ]]; then
  echo "打包中止，发现非原生的服务组件。" >&2
  exit 1
fi
SIGN_ID="${CODESIGN_IDENTITY:--}"
ENTITLEMENTS="app/Resources/Archive.entitlements"
if [[ "$WEBRTC_ON" == "1" ]]; then
  /usr/bin/codesign --force --options runtime --sign "$SIGN_ID" "$APP/Contents/Frameworks/WebRTC.framework"
  if [[ "$SIGN_ID" == "-" ]]; then
    ENTITLEMENTS="$STAGE/Archive-adhoc-webrtc.entitlements"
    CLIENT_ENTITLEMENTS="$STAGE/ecu-client-adhoc-webrtc.entitlements"
    cp app/Resources/Archive.entitlements "$ENTITLEMENTS"
    /usr/libexec/PlistBuddy -c "Add :com.apple.security.cs.disable-library-validation bool true" "$ENTITLEMENTS"
    cat > "$CLIENT_ENTITLEMENTS" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>com.apple.security.cs.disable-library-validation</key><true/></dict></plist>
PLIST
    /usr/bin/codesign --force --options runtime --entitlements "$CLIENT_ENTITLEMENTS" --sign "$SIGN_ID" "$BIN/ecu-client"
  else
    /usr/bin/codesign --force --options runtime --sign "$SIGN_ID" "$BIN/ecu-client"
  fi
fi
/usr/bin/codesign --force --options runtime --sign "$SIGN_ID" "$BIN/ecu-hub" "$BIN/ecu-mcp" "$BIN/ecu-connect"
/usr/bin/codesign --force --options runtime --entitlements "$ENTITLEMENTS" --sign "$SIGN_ID" "$APP"
/usr/bin/codesign --verify --strict --deep "$APP"
"$BIN/Ex C-use" --verify-install "$STAGE"
"$BIN/ecu-mcp" </dev/null >/dev/null
if [[ "$WEBRTC_ON" == "1" ]]; then
  "$BIN/ecu-client" --help >/dev/null
fi

# 原子移入输出目录。并发构建时同样保留先完成的应用。
python3 -I -B - "$APP" "$FINAL" <<'PY'
import ctypes, os, sys
rename = ctypes.CDLL(None, use_errno=True).renamex_np
rename.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint]
if rename(os.fsencode(sys.argv[1]), os.fsencode(sys.argv[2]), 4) != 0:  # RENAME_EXCL
    raise OSError(ctypes.get_errno(), "输出位置已占用或不可写。")
PY
echo "已构建并校验 $FINAL"
