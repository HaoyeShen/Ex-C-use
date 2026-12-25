"""验证交付检查器的失败路径。只处理指定目录的副本，不执行待测 PE。"""
import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

SCRIPT = Path(__file__).resolve().parents[1] / "phase0.py"


def run(folder, report, *options, ok):
    result = subprocess.run([sys.executable, "-I", "-B", "-X", "utf8", str(SCRIPT), "--bin", str(folder),
                             "--report", str(report), *options], capture_output=True, timeout=30)
    if (result.returncode == 0) != ok:
        raise RuntimeError("检查器退出状态不符合预期")
    data = json.loads(report.read_text(encoding="utf-8"))
    if data["windows_native_passed"] or data["tests"]:
        raise RuntimeError("静态检查被错误记为原生通过")
    return data


def main(source):
    with tempfile.TemporaryDirectory(prefix="ecu-check-") as tmp:
        root = Path(tmp)
        programs = root / "bin"
        shutil.copytree(source, programs)
        data = run(programs, root / "valid.json", "--inspect-only", ok=True)
        if len(data["pe"]) != 9:
            raise RuntimeError("交付数量错误")
        if sys.platform != "win32":
            run(programs, root / "gate.json", ok=False)
        if data["onnx"]:
            dll = programs / "onnxruntime.dll"
            dll.write_bytes(b"invalid")
            run(programs, root / "ort.json", "--inspect-only", ok=False)
            shutil.copyfile(source / dll.name, dll)
        target = programs / "test_ecu_hub_mcp.exe"
        original = target.read_bytes()
        target.unlink()
        run(programs, root / "missing.json", "--inspect-only", ok=False)
        target.write_bytes(original[:128])
        run(programs, root / "truncated.json", "--inspect-only", ok=False)
        invalid = bytearray(original)
        location, = struct.unpack_from("<I", original, 0x3c)
        struct.pack_into("<H", invalid, location + 4, 0x14c)
        target.write_bytes(invalid)
        run(programs, root / "arch.json", "--inspect-only", ok=False)
        target.write_bytes(original.replace(b"_wassert", b"disabled").replace(b"_assert", b"disable"))
        run(programs, root / "assertions.json", "--inspect-only", ok=False)
    print("交付检查器正向与失败路径测试通过。")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    main(parser.parse_args().bin.resolve())
