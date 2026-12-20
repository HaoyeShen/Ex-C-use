#!/bin/bash
# Build the independent Apple Silicon application from a verified 0.3.0 runtime.
# This script only stages a new copy, never launches or replaces the source app.
set -euo pipefail
cd "$(dirname "$0")/.."
SOURCE="${ECU_RUNTIME_APP:?Set ECU_RUNTIME_APP to the pinned 0.3.0 runtime bundle}"
ORIGINAL=eced2d3983627a46f5fcd0eca7a4df15c96c928886f2afc7ac9651ec5b6deb38
MANIFEST=641ceb416c94972d31e540be06cb5856806f5bfaff692238da5f9a824283bd96
NAME="Ex C-use"
[ "$(uname -m)" = arm64 ] || { echo "This build uses the Apple Silicon runtime";exit 1; }
[ -n "$1" ] && [ -d "$1" ] || { echo "Provide an output directory"; exit 1; }
OUT="$(cd "$1" && pwd -P)"
[ ! -e "$OUT/$NAME.app" ] || { echo "Target already exists, refusing to overwrite it";exit 1; }
verify_hash() {
    local file="$1" expected="$2"
    [ "$(/usr/bin/shasum -a 256 "$file" | /usr/bin/awk '{ print $1 }')" = "$expected" ] || { echo "Runtime does not match the pinned source"; exit 1; }
}
upstream_exec=$(/usr/libexec/PlistBuddy -c "Print :CFBundleExecutable" "$SOURCE/Contents/Info.plist")
[[ "$upstream_exec" =~ ^[A-Za-z][A-Za-z0-9]+$ ]] || { echo "Runtime executable name mismatch";exit 1; }
verify_hash "$SOURCE/Contents/MacOS/$upstream_exec" "$ORIGINAL"
verify_hash "$SOURCE/Contents/Resources/brain/manifest.json" "$MANIFEST"
/usr/bin/codesign --verify --strict --deep "$SOURCE"
swift build -c release -j 6 --product ArchiveApp -Xswiftc -file-prefix-map -Xswiftc "$PWD=Archive" -Xswiftc -debug-prefix-map -Xswiftc "$PWD=Archive"
STAGE="$(/usr/bin/mktemp -d "$OUT/.c-use-build.XXXXXXXX")"
trap '/bin/rm -rf "$STAGE"' EXIT
APP="$STAGE/$NAME.app"
RES="$APP/Contents/Resources"
EXE="$APP/Contents/MacOS/$NAME"
mkdir -p "$RES" "$APP/Contents/MacOS"
cp .build/release/ArchiveApp "$EXE"
/usr/bin/strip -S "$EXE"
cp ../LICENSE "$RES/LICENSE.txt"
cp Resources/ArchiveConnect.py "$RES/ArchiveConnect.py"
cp -R Resources/Skills "$RES/Skills"
printf 'APPL????' > "$APP/Contents/PkgInfo"
cp "$SOURCE/Contents/Resources/model_picks.json" "$RES/"
/usr/bin/ditto "$SOURCE/Contents/Resources/brain" "$RES/brain"
PKGS="$RES/brain/python/lib/python3.13/site-packages"
runtime_package="$(printf '%s' "$upstream_exec" | LC_ALL=C /usr/bin/tr '[:upper:]' '[:lower:]')"
# Only prune the two known filesets from the fresh stage.
[ -d "$PKGS/$runtime_package" ] && [ -d "$PKGS/$runtime_package-0.3.0.dist-info" ] || exit 1
/bin/rm -rf "$PKGS/$runtime_package" "$PKGS/$runtime_package-0.3.0.dist-info"
../cpp/build.sh
scripts/stage-speech-runtime.sh "$APP/Contents"
cp ../cpp/build/ecu-hub "$APP/Contents/MacOS/ecu-hub"
cp ../cpp/build/ecu-mcp "$APP/Contents/MacOS/ecu-mcp"
cp ../cpp/build/ecu-connect "$APP/Contents/MacOS/ecu-connect"
/usr/bin/strip -S "$APP/Contents/MacOS/ecu-hub" "$APP/Contents/MacOS/ecu-mcp" "$APP/Contents/MacOS/ecu-connect"
/usr/bin/ditto ../src/ex_c_use "$PKGS/ex_c_use"
/usr/bin/find "$PKGS/ex_c_use" -type d -name __pycache__ -prune -exec /bin/rm -rf {} +
python3 -I -B - "$APP" <<'PY'
from pathlib import Path
import sys,json,plistlib
app=Path(sys.argv[1])
meta = plistlib.loads(Path("Resources/Archive-Info.plist").read_bytes())
meta.update({
    "CFBundleIdentifier":"local.ex-c-use",
    "CFBundleName":"Ex C-use",
    "CFBundleDisplayName":"Ex C-use",
    "CFBundleExecutable":"Ex C-use",
    "CFBundleDevelopmentRegion":"zh_CN",
    "CFBundleIconFile":"AppIcon",
    "LSMinimumSystemVersion":"14.0",
    "LSUIElement":True,
    "NSHighResolutionCapable":True,
    "NSAccessibilityUsageDescription":"Ex C-use 需要控制权限，才能按你的指示点击和输入。",
    "NSAppleEventsUsageDescription":"Ex C-use 需要按你的指示操作你选择的应用。",
    "NSScreenCaptureUsageDescription":"Ex C-use 需要查看你共享的屏幕或窗口，以定位目标和核对操作。",
    "NSMicrophoneUsageDescription":"Ex C-use 仅在你使用语音输入或实时语音时聆听。",
    "NSSpeechRecognitionUsageDescription":"在你使用语音输入时，可选用本机语音识别。",
    "NSHumanReadableCopyright":"Ex C-use · MIT 许可协议 · 详见 Resources/LICENSE.txt"
})
(app/"Contents/Info.plist").write_bytes(plistlib.dumps(meta))
manifest=app/"Contents/Resources/brain/manifest.json"
data=json.loads(manifest.read_bytes())
source_key=next(k for k,v in data.items() if isinstance(v,dict) and v.get("commit")=="8fc22dd0255aebf05d1aa777dd2920ebdcdd472a")
data["source"]=data.pop(source_key)
data["edition"]={"name":"Ex C-use","version":meta["CFBundleShortVersionString"],"upstream":"0.3.0"}
manifest.write_text(json.dumps(data,indent=2)+"\n")
PY
.build/release/ArchiveApp --icon "$STAGE/Icon.png"
ICON="$STAGE/AppIcon.iconset"
mkdir -p "$ICON"
for size in 16 32 128 256 512; do
    /usr/bin/sips --resampleHeightWidth "$size" "$size" "$STAGE/Icon.png" --out "$ICON/icon_$(printf '%sx%s' "$size" "$size").png" >/dev/null
    twice=$((size*2))
    /usr/bin/sips --resampleHeightWidth "$twice" "$twice" "$STAGE/Icon.png" --out "$ICON/icon_$(printf '%sx%s' "$size" "$size")@2x.png" >/dev/null
done
/usr/bin/iconutil -c icns "$ICON" -o "$RES/AppIcon.icns"
/usr/bin/codesign --force --deep --sign - --options runtime --entitlements Resources/Archive.entitlements "$APP"
/usr/bin/codesign --verify --strict --deep "$APP"
/usr/bin/plutil -lint "$APP/Contents/Info.plist"
"$EXE" --verify-install "$STAGE"
"$APP/Contents/MacOS/ecu-mcp" </dev/null >/dev/null
[ -x "$APP/Contents/MacOS/ecu-hub" ] && [ -x "$APP/Contents/MacOS/ecu-mcp" ]
mv "$APP" "$OUT/"
echo "Verified and built $OUT/$NAME.app"
