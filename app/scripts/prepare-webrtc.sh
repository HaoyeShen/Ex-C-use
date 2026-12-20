#!/bin/bash
# 获取可选的公开 WebRTC 框架，不更改默认构建和安装。
set -euo pipefail
umask 077
tools_dir="$(cd "$(dirname "$0")/.." && pwd -P)/.tools"
mkdir -p "$tools_dir"
stage="$(mktemp -d "$tools_dir/.webrtc.XXXXXXXX")"
trap 'rm -rf -- "$stage"' EXIT
archive="${WEBRTC_ZIP:-$stage/WebRTC.zip}"
if [[ -z "${WEBRTC_ZIP:-}" ]]; then
    /usr/bin/curl --fail --show-error --location --silent --proto '=https' --proto-redir '=https' \
        --retry 2 'https://github.com/stasel/WebRTC/releases/download/159.0.0/WebRTC-M159.xcframework.zip' -o "$archive"
fi
digest="$(/usr/bin/shasum -a 256 "$archive" | /usr/bin/awk '{print $1}')"
if [[ "$digest" != 34c3be7fbb40818e1f56215d58998811771692c8324d4583a1237ecc6fbaffa7 ]]; then
    echo "WebRTC M159 归档校验失败。" >&2
    exit 2
fi
/usr/bin/ditto -x -k "$archive" "$stage"
framework=WebRTC.xcframework
[[ -f "$stage/$framework/macos-x86_64_arm64/WebRTC.framework/WebRTC" ]]
python3 -I -B - "$stage/$framework" "$tools_dir/$framework" <<'PYCODE'
import ctypes
import errno
import filecmp
import os
from pathlib import Path
import sys

source, destination = map(Path, sys.argv[1:])
rename = ctypes.CDLL(None, use_errno=True).renamex_np
rename.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint]

def match(left, right):
    if left.is_symlink() or right.is_symlink():
        return left.is_symlink() and right.is_symlink() and left.readlink() == right.readlink()
    if left.is_dir():
        return right.is_dir() and {p.name for p in left.iterdir()} == {p.name for p in right.iterdir()} and all(
            match(entry, right / entry.name) for entry in left.iterdir()
        )
    return right.is_file() and filecmp.cmp(left, right, shallow=False)

if rename(os.fsencode(source), os.fsencode(destination), 4) != 0:  # RENAME_EXCL
    if ctypes.get_errno() != errno.EEXIST or not match(source, destination):
        raise SystemExit("现有框架与校验后的 M159 不一致，或无法写入构建目录。")
PYCODE
echo "WebRTC M159 已校验：$tools_dir/$framework"
