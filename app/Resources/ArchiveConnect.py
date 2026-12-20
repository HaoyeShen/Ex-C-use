"""兼容旧版脚本调用。接入逻辑由 C++20 ecu-connect 统一处理。"""
import os
from pathlib import Path
import sys

if __name__ == "__main__":
    root = Path(__file__).resolve().parents[2]
    connector = root / "Contents/MacOS/ecu-connect"
    if not connector.is_file() and (root / "cpp/build.sh").is_file():
        connector = root / "cpp/build/ecu-connect"
    try:
        os.execv(connector, [str(connector), *sys.argv[1:]])
    except OSError:
        sys.exit("无法启动本机接入工具，请检查 Ex C-use 是否安装完整。")
