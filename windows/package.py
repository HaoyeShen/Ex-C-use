"""从隔离构建目录生成可在 Windows 复测的最小压缩包。"""
import argparse
import hashlib
import os
from pathlib import Path
import runpy
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
VALIDATE = runpy.run_path(str(HERE / "phase0.py"))


def package(folder, dest, llvm_license):
    result, ort = VALIDATE["inspect"](folder)
    name = "ECU-1.3.19-windows-x64-phase0" + ("-onnx" if ort else "")
    files = {}
    def add(rel, path):
        if path.is_symlink() or not path.is_file():
            raise RuntimeError("无法收录文件 " + rel)
        data = path.read_bytes()
        if rel.endswith(".cmd"):
            data = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
        files[rel] = data
    for binary in result:
        add("bin/" + binary + ".exe", folder / (binary + ".exe"))
    if ort:
        for item in VALIDATE["RUNTIME"]:
            add("bin/" + item, folder / item)
        for item in [*VALIDATE["SPEECH"], "onnx-asr-LICENSE.txt"]:
            rel = "Resources/Speech/" + item
            add("bin/" + rel, folder / rel)
        for item in ["onnxruntime-LICENSE.txt", "onnxruntime-ThirdPartyNotices.txt"]:
            add("bin/Resources/" + item, folder / "Resources" / item)
    for source in ("phase0.py", "Run-Phase0.cmd", "tests/phase0_session.py", "README.md", "VERIFICATION.md"):
        add(source, HERE / source)
    add("LICENSE", ROOT / "LICENSE")
    add("licenses/tomlplusplus-LICENSE.txt", ROOT / "cpp/vendor/tomlplusplus/LICENSE")
    add("licenses/LLVM-LICENSE.txt", llvm_license)
    add("protocol/ex_c_use-protocol.v1.json", ROOT / "protocol/ex_c_use-protocol.v1.json")
    files["SHA256SUMS"] = "".join(f"{hashlib.sha256(data).hexdigest()}  {key}\n"
                                    for key, data in sorted(files.items())).encode()
    dest.mkdir(parents=True, exist_ok=True)
    target = dest / (name + ".zip")
    with zipfile.ZipFile(target, "x", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for rel, data in sorted(files.items()):
            info = zipfile.ZipInfo(f"{name}/{rel}", date_time=(2026, 12, 21, 0, 0, 0))
            info.external_attr = 0o100644 << 16
            archive.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
    with zipfile.ZipFile(target) as archive:
        if archive.testzip() is not None:
            raise RuntimeError("压缩包 CRC 校验失败")
    print(target.name, hashlib.sha256(target.read_bytes()).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    default = Path(os.environ.get("LLVM_MINGW_ROOT", ".")) / "LICENSE.TXT"
    parser.add_argument("--llvm-license", type=Path, default=default)
    args = parser.parse_args()
    package(args.bin.resolve(), args.out, args.llvm_license)
