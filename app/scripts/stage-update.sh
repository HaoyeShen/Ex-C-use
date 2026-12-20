#!/bin/bash
# Incremental packaging from the signed, unmodified 1.3.17 distribution.
# Keep signing separate so the candidate can be tested before the one final signature.
set -euo pipefail
cd "$(dirname "$0")/../.."
if [ "$#" -ne 2 ] || [[ "$1" != /* || "$2" != /* ]]; then
  echo "请提供基础应用和输出目录的绝对路径。" >&2
  exit 64
fi
BASE="$1"
OUT="$2"
APP="$OUT/Ex C-use.app"
if [[ -e "$APP" || -L "$APP" || ! -d "$BASE" || -L "$BASE" ]]; then
  echo "基础应用无效，或输出目录已有同名文件。已保留原文件。" >&2
  exit 1
fi
/usr/bin/codesign --verify --strict --deep "$BASE"
/usr/bin/codesign -dvvv "$BASE" 2>&1 | grep -x 'CDHash=12d426523ce518f86daaa654010467622b5f2547' >/dev/null || {
  echo "基础应用与已核验的 1.3.17 交付包不符。" >&2
  exit 1
}
for file in app/.build/release/ArchiveApp cpp/build/ecu-{hub,mcp,connect} src/ex_c_use/libecu_fast.dylib; do
  [ -x "$file" ] || { echo "缺少 ${file}，请先完成构建。" >&2; exit 1; }
done
mkdir -p "$OUT"
STAGE="$(mktemp -d "$OUT/.ecu-stage.XXXXXXXX")"
CONTENTS="$STAGE/Ex C-use.app/Contents"
RES="$CONTENTS/Resources"
PACKAGE="$RES/brain/python/lib/python3.13/site-packages/ex_c_use"
/usr/bin/ditto "$BASE" "$STAGE/Ex C-use.app"
cp app/.build/release/ArchiveApp "$CONTENTS/MacOS/Ex C-use"
cp cpp/build/ecu-{hub,mcp,connect} "$CONTENTS/MacOS/"
/usr/bin/strip -S "$CONTENTS/MacOS/Ex C-use" "$CONTENTS"/MacOS/ecu-{hub,mcp,connect}
cp app/Resources/Archive-Info.plist "$CONTENTS/Info.plist"
cp app/Resources/ArchiveConnect.py "$RES/"
cp LICENSE "$RES/LICENSE.txt"
app/scripts/stage-speech-runtime.sh "$CONTENTS"
/usr/bin/ditto app/Resources/Skills "$RES/Skills"
python3 -I -B - "$CONTENTS" "$PACKAGE" "$APP" <<'PY'
from pathlib import Path
import ctypes, json, os, plistlib, shutil, sys
contents, package, app = map(Path, sys.argv[1:])
src = Path("src/ex_c_use")
for path in sorted(src.rglob("*")):
    if not path.is_file() or path.name == ".DS_Store" or "__pycache__" in path.parts:
        continue
    if path.is_symlink():
        sys.exit("源码包中有未预期的符号链接。")
    dest = package / path.relative_to(src)
    if dest.resolve() != dest or not package.is_dir():
        sys.exit("应用内运行时路径异常。")
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(path, dest)
info = plistlib.loads((contents / "Info.plist").read_bytes())
if info["CFBundleIdentifier"] != "local.ex-c-use" or info["CFBundleExecutable"] != "Ex C-use":
    sys.exit("应用标识或可执行文件名不符。")
manifest = contents / "Resources/brain/manifest.json"
data = json.loads(manifest.read_bytes())
data["edition"]["version"] = info["CFBundleShortVersionString"]
manifest.write_text(json.dumps(data, indent=2) + "\n")
# Atomic placement without overwriting another build that finished in the meantime.
rename = ctypes.CDLL(None, use_errno=True).renamex_np
rename.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint]
if rename(os.fsencode(contents.parent), os.fsencode(app), 4) != 0:  # RENAME_EXCL
    raise OSError(ctypes.get_errno(), "输出位置已占用或不可写。")
PY
rmdir "$STAGE"
/usr/bin/plutil -lint "$APP/Contents/Info.plist"
echo "已生成待签名副本 ${APP}。完成回归验证后再统一签名。"
