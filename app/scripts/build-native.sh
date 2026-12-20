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
./app/scripts/test.sh -j "${JOBS:-6}"
(
  cd app
  swift build -c release -j "${JOBS:-6}" --product ArchiveApp \
    -Xswiftc -file-prefix-map -Xswiftc "$PWD=Archive" \
    -Xswiftc -debug-prefix-map -Xswiftc "$PWD=Archive"
)

STAGE="$(mktemp -d "$OUT/.ecu-native.XXXXXXXX")"
trap 'rm -rf "$STAGE"' EXIT
APP="$STAGE/Ex C-use.app"
BIN="$APP/Contents/MacOS"
RES="$APP/Contents/Resources"
mkdir -p "$BIN" "$RES"
cp app/.build/release/ArchiveApp "$BIN/Ex C-use"
cp cpp/build/ecu-{hub,mcp,connect} "$BIN/"
/usr/bin/strip -S "$BIN/Ex C-use" "$BIN"/ecu-{hub,mcp,connect}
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
app/.build/release/ArchiveApp --icon "$STAGE/icon.png"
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
/usr/bin/codesign --force --deep --options runtime --entitlements app/Resources/Archive.entitlements --sign - "$APP"
/usr/bin/codesign --verify --strict --deep "$APP"
"$BIN/Ex C-use" --verify-install "$STAGE"
"$BIN/ecu-mcp" </dev/null >/dev/null

# 原子移入输出目录。并发构建时同样保留先完成的应用。
python3 -I -B - "$APP" "$FINAL" <<'PY'
import ctypes, os, sys
rename = ctypes.CDLL(None, use_errno=True).renamex_np
rename.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint]
if rename(os.fsencode(sys.argv[1]), os.fsencode(sys.argv[2]), 4) != 0:  # RENAME_EXCL
    raise OSError(ctypes.get_errno(), "输出位置已占用或不可写。")
PY
echo "已构建并校验 $FINAL"
