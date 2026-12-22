"""为已签名的 Ex C-use 制作本地分发镜像。不会重新签名或安装输入的应用。"""
import argparse
import hashlib
import os
from pathlib import Path
import plistlib
import re
import subprocess
import tempfile

import dmgbuild

ROOT = Path(__file__).resolve().parents[2]
NAME = "Ex C-use.app"


def run(*args):
    subprocess.run(args, check=True)


def digest(file):
    with file.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def verify(app):
    if app.name != NAME or app.is_symlink():
        raise SystemExit("请提供 Ex C-use.app 的真实路径。")
    meta = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    version = meta["CFBundleShortVersionString"]
    if (meta["CFBundleIdentifier"] != "local.ex-c-use" or
            meta["CFBundleExecutable"] != "Ex C-use" or
            not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version)):
        raise SystemExit("应用标识、主程序名或版本不符。")
    run("/usr/bin/codesign", "--verify", "--strict", "--deep", app)
    for binary in ("Ex C-use", "ecu-hub", "ecu-mcp", "ecu-connect"):
        run("/usr/bin/lipo", app / "Contents/MacOS" / binary, "-verify_arch", "arm64")
    return version


def bundle_manifest(app):
    """比较内容及可执行位，按链接本身核对 framework 的多个入口。"""
    root = app.resolve(strict=True)
    entries = {}

    def collect(directory):
        for item in directory.iterdir():
            name = item.relative_to(root)
            if item.is_symlink():
                target = os.readlink(item)
                if os.path.isabs(target) or not item.resolve(strict=True).is_relative_to(root):
                    raise SystemExit(f"应用内的链接指向包外或使用了绝对路径，已停止打包。{name}")
                entries[name] = ("link", target)
            elif item.is_dir():
                entries[name] = ("directory",)
                collect(item)
            elif item.is_file():
                entries[name] = ("file", item.stat().st_mode & 0o111, digest(item))
            else:
                raise SystemExit(f"无法核对应用内的特殊文件，已停止打包。{name}")

    collect(root)
    return entries


def check_image(image, source, work):
    run("/usr/bin/hdiutil", "verify", "-quiet", image)
    run("/usr/bin/codesign", "--verify", "--strict", image)
    mount = work / "check"
    mount.mkdir()
    run("/usr/bin/hdiutil", "attach", "-quiet", "-readonly", "-nobrowse",
        "-noautoopen", "-mountpoint", mount, image)
    try:
        copy = mount / NAME
        verify(copy)
        if os.readlink(mount / "Applications") != "/Applications":
            raise SystemExit("应用程序文件夹链接无效。")
        if bundle_manifest(source) != bundle_manifest(copy):
            raise SystemExit("镜像中应用的文件、链接或执行权限与原件不一致。")
    finally:
        run("/usr/bin/hdiutil", "detach", "-quiet", mount)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", type=Path, default=ROOT / "dist" / NAME,
                        help="已签名的应用路径")
    parser.add_argument("--out", type=Path, default=ROOT / "dist",
                        help="DMG 和校验文件的输出目录")
    options = parser.parse_args()
    app = options.app.absolute()
    version = verify(app)
    out = options.out.resolve()
    if out.is_relative_to(app.resolve()):
        raise SystemExit("请把镜像输出到应用包之外。")
    out.mkdir(parents=True, exist_ok=True)
    filename = f"Ex-C-use-{version}-macOS-arm64.dmg"
    final = out / filename
    sums = out / (filename + ".sha256")
    if os.path.lexists(final) or os.path.lexists(sums):
        raise SystemExit("目标镜像或校验文件已存在，请改用新目录。")
    with tempfile.TemporaryDirectory(dir=out, prefix=".ecu-dmg-") as tmp:
        work = Path(tmp)
        image = work / filename
        run("/usr/bin/swift", ROOT / "app/scripts/dmg-background.swift", work, version)
        dmgbuild.build_dmg(str(image), f"Ex C-use {version}", settings={
            "format": "ULMO",
            "compression_level": 7,
            "files": [str(app)],
            "symlinks": {"Applications": "/Applications"},
            "icon": str(app / "Contents/Resources/AppIcon.icns"),
            "background": str(work / "background.png"),
            "icon_locations": {NAME: (163, 185), "Applications": (477, 185)},
            # 不对应用写入 FinderInfo，保留原包的严格签名校验。
            "window_rect": ((160, 140), (640, 370)),
            "icon_size": 108,
            "text_size": 14,
        })
        run("/usr/bin/codesign", "--sign", "-", "--identifier", "local.ex-c-use.dmg", image)
        check_image(image, app, work)
        checksum = work / sums.name
        checksum.write_text(f"{digest(image)}  {filename}\n", encoding="utf-8")
        # 在同一个卷内发布，已有文件会让 link 失败，保留原文件。
        os.link(image, final)
        os.link(checksum, sums)
    print(f"已校验 {final}\n{sums.read_text().strip()}")


if __name__ == "__main__":
    main()
