"""ECU Windows 第 0 阶段，检查二进制或在原生 Windows 上运行隔离测试。仅使用 Python 标准库。"""
import argparse
import ctypes
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
BASE = "4bfc6fd85a711eab780cff37c4482282116dddcc"
MANDATORY = tuple("test_ecu_" + name for name in ("fast", "json", "commands", "hub_mcp", "planner"))
SUITES = MANDATORY + ("test_ecu_speech", "test_windows_boundary")
PROGRAMS = ("ecu-hub", "ecu-mcp") + SUITES
RUNTIME = {"onnxruntime.dll": "dec964ab1ee36cc9b0ae247d13b376627992fc57dec0454354017ab8fd84f1ea",
           "onnxruntime_providers_shared.dll": "a2b3a50956aa75a9879c8472bc7df4f7a8072bcd2db19a1b7d988e7688f293ef"}


SPEECH = {"nemo128.onnx": "52a876971ab68a567d3654ae5790234601146ca2808381204e00fdc5b99a3c07",
          "whisper128.onnx": "f0ab1f0834a33dccc08533a86c29b62c3459c80d1e1189765f0d9ab51aabbae7",
          "whisper80.onnx": "208ae62d0613e5adcca534c4bca9a7142d75128cd064d38ba672e1c0062a3f86"}


def require(value, message):
    if not value:
        raise RuntimeError(message)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def native():
    if os.name != "nt" or sys.platform != "win32":
        return False
    version = sys.getwindowsversion()
    return (version.major == 10 and version.build >= 10240 and version.product_type == 1 and
            not hasattr(ctypes.WinDLL("ntdll"), "wine_get_version"))


def inventory():
    paths = {name: bool(shutil.which(name)) for name in ("cl", "clang-cl", "clang++", "cmake", "git", "ninja", "ollama")}
    sdk = os.environ.get("WindowsSdkDir", "")
    sdk_home = Path(sdk) if sdk else Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / "Windows Kits/10"
    sdk_ok = os.name == "nt" and any((sdk_home / "Include").glob("*/um/[Ww]indows.h"))
    vs_tool = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if os.name == "nt" and not paths["cl"] and vs_tool.is_file():
        result = subprocess.run([str(vs_tool), "-latest", "-products", "*", "-requires",
                                 "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
                                capture_output=True, timeout=10)
        paths["vs_cpp_installed"] = bool(result.returncode == 0 and result.stdout.strip())
    def has_files(name, pattern):
        root = os.environ.get(name)
        return bool(root and Path(root).is_dir() and any(Path(root).glob(pattern)))
    return {
        "os": platform.system(), "release": platform.release(), "arch": platform.machine(),
        "windows_native": native(), "python": platform.python_version(), "tools": paths,
        "WindowsSDK": sdk_ok,
        "ONNX_SDK_env": has_files("ECU_ONNXRUNTIME_ROOT", "lib/onnxruntime.lib") or
                        has_files("ONNXRUNTIME_ROOT", "lib/onnxruntime.lib"),
        "WebRTC_env": has_files("WEBRTC_ROOT", "**/webrtc.lib"),
        "api_key_env_present": {k: bool(os.environ.get(k)) for k in
            ("OPENAI_API_KEY", "GEMINI_API_KEY", "DASHSCOPE_API_KEY", "ANTHROPIC_API_KEY")},
    }


def pe_info(path):
    """仅读取本次生成的 PE32+ 文件，检查机器类型、保护标志和导入 DLL。"""
    data = path.read_bytes()
    def u16(at):
        return struct.unpack_from("<H", data, at)[0]
    def u32(at):
        return struct.unpack_from("<I", data, at)[0]
    pe = u32(0x3C)
    opt = pe + 24
    require(data.startswith(b"MZ") and data[pe:pe + 4] == b"PE\0\0" and u16(pe + 4) == 0x8664 and
            u16(opt) == 0x20B and not u16(pe + 22) & 0x2000, "预期 Windows x64 可执行文件 " + path.name)
    flags = u16(opt + 70)
    require(flags & 0x140 == 0x140 and u16(opt + 68) == 3, "PE 标志不符合控制台程序要求 " + path.name)
    sections = opt + u16(pe + 20)
    def position(rva):
        for i in range(u16(pe + 6)):
            sec = sections + 40 * i
            delta = rva - u32(sec + 12)
            if 0 <= delta < u32(sec + 16):
                return u32(sec + 20) + delta
        raise RuntimeError("无法读取导入表 " + path.name)
    at = position(u32(opt + 120))
    dlls = []
    for _ in range(256):
        name = u32(at + 12)
        if not name:
            break
        start = position(name)
        end = data.index(b"\0", start, start + 260)
        dlls.append(data[start:end].decode("ascii").lower())
        at += 20
    require(dlls and not any("python" in dep for dep in dlls), "发现不符合要求的运行时依赖")
    if path.stem in SUITES:
        require(b"_wassert" in data or b"_assert" in data, "无法确认测试断言已保留 " + path.name)
    if path.stem == "ecu-hub":
        require({"ws2_32.dll", "bcrypt.dll", "winhttp.dll", "advapi32.dll"}.issubset(dlls), "缺少原生 Hub 依赖")
    if path.stem == "ecu-mcp":
        require((b"1.3.23-cpp20" in data or b"1.3.19-cpp20" in data) and all(("ex_c_use_" + name).encode() in data for name in
            "observe windows controls step act keys sequence stop tasks task_status run_task set_mode decide point".split()),
            "MCP 版本或工具标识缺失")
    return {"sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data), "imports": sorted(dlls),
            "target": "PE32+ x64", "aslr": True, "nx": True}


def inspect(folder):
    results = {}
    for name in PROGRAMS:
        path = folder / (name + ".exe")
        require(path.is_file() and not path.is_symlink(), "缺少文件或遇到链接 " + path.name)
        results[name] = pe_info(path)
    ort = "onnxruntime.dll" in results["ecu-hub"]["imports"]
    require(ort == (folder / "onnxruntime.dll").is_file(), "ONNX 运行库与服务构建选项不匹配")
    if ort:
        for file, digest in RUNTIME.items():
            require(sha(folder / file) == digest, "ONNX Runtime 文件校验失败 " + file)
        for name, digest in SPEECH.items():
            require(sha(folder / "Resources/Speech" / name) == digest, "语音预处理器校验失败 " + name)
    manifest = HERE / "SHA256SUMS"
    if folder == (HERE / "bin").resolve():
        require(manifest.is_file() and not manifest.is_symlink(), "缺少有效的交付清单 SHA256SUMS")
        indexed = set()
        for line in manifest.read_text(encoding="utf-8").splitlines():
            digest, rel = line.split("  ", 1)
            path = HERE / rel
            require(rel not in indexed and not path.is_symlink() and path.resolve().is_relative_to(HERE)
                    and path.is_file() and sha(path) == digest, "交付清单校验失败 " + rel)
            indexed.add(rel)
        required = {"tests/phase0_session.py", "Run-Phase0.cmd", "phase0.py"}
        require(required <= indexed and all(f"bin/{n}.exe" in indexed for n in PROGRAMS), "交付清单不完整")
        require(all(p.relative_to(HERE).as_posix() in indexed for p in folder.rglob("*") if p.is_file()),
                "程序目录含清单外文件，请使用干净解压目录")
    return results, ort


def execute(folder, ort, output):
    require(native(), "当前不是原生 Windows 10/11 客户端。已停止，未执行 Windows 测试。")
    require(sys.version_info >= (3, 10), "请使用 Python 3.10 或更高版本。")
    require(struct.calcsize("P") == 8 and platform.machine().lower() in ("amd64", "x86_64"), "本轮验收要求 x64 Windows 及 x64 Python。")
    if ort:
        for lib in ("msvcp140.dll", "msvcp140_1.dll", "vcruntime140.dll", "vcruntime140_1.dll"):
            require((Path(os.environ["SYSTEMROOT"]) / "System32" / lib).is_file(), "缺少 x64 Visual C++ 运行库 " + lib)
    record = output["tests"]
    with tempfile.TemporaryDirectory(prefix="ecu-phase0-") as name:
        work = Path(name)
        env = {k: os.environ[k] for k in ("SYSTEMROOT", "WINDIR", "COMSPEC", "SystemDrive") if k in os.environ}
        env["PATH"] = str(Path(env["SYSTEMROOT"]) / "System32")
        env.update({k: name for k in ("HOME", "LOCALAPPDATA", "APPDATA", "USERPROFILE", "TMP", "TEMP")})
        env["PYTHONUTF8"] = "1"
        for test in SUITES + ("phase0_session",):
            command = [str(folder / (test + ".exe"))]
            if test == "phase0_session":
                command = [sys.executable, "-I", "-B", "-X", "utf8", str(HERE / "tests/phase0_session.py"),
                           "--bin", str(folder)]
            entry = {"name": test, "passed": False}
            record.append(entry)
            start = time.monotonic()
            try:
                run = subprocess.run(command, cwd=work, env=env, stdin=subprocess.DEVNULL,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=90)
                entry["exit"] = run.returncode
                entry["duration_ms"] = round((time.monotonic() - start) * 1000, 1)
                expect = ("Windows 跨进程协议回归通过" if test == "phase0_session" else test).encode()
                entry["passed"] = run.returncode == 0 and expect in run.stdout and (
                    test == "phase0_session" or b"PASS" in run.stdout)
            except subprocess.TimeoutExpired:
                entry["timeout"] = True
            print(("通过 " if entry["passed"] else "失败 ") + test, flush=True)
            require(entry["passed"], f"{test} 未通过，已停止。可在隔离环境单独运行此项查看断言。")
        require(len(record) == 8 and all(t["passed"] for t in record), "测试清单不完整")
        output["windows_native_passed"] = True


def main():
    parser = argparse.ArgumentParser(description="ECU 1.3.19 Windows 第 0 阶段验收")
    parser.add_argument("--bin", type=Path, default=HERE / "bin", help="程序目录")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--inventory", action="store_true", help="只核对当前环境")
    group.add_argument("--inspect-only", action="store_true", help="只检查 PE 及交付清单，不执行任何程序")
    parser.add_argument("--report", type=Path, help="创建新的 JSON 报告，拒绝覆盖现有文件")
    args = parser.parse_args()
    data = {"baseline": BASE, "version": "1.3.19", "windows_native_passed": False, "tests": [],
            "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat()}
    if args.report and args.report.exists():
        parser.error("报告路径已存在，请使用新文件名。")
    try:
        data["environment"] = inventory()
        print(json.dumps(data["environment"], ensure_ascii=False, indent=2))
        if args.inventory:
            return 0
        folder = args.bin.resolve()
        data["pe"], data["onnx"] = inspect(folder)
        data["manifest_checked"] = folder == (HERE / "bin").resolve()
        print("静态检查完成，共 9 个 Windows x64 程序。")
        if args.inspect_only:
            print("未运行 Windows 原生测试。")
            return 0
        execute(folder, data["onnx"], data)
        print("Windows 第 0 阶段的 7 组 C++ 与跨进程协议测试已通过。未执行图形桌面测试。")
        return 0
    except (OSError, ValueError, RuntimeError, struct.error, subprocess.SubprocessError) as exc:
        message = str(exc) if isinstance(exc, RuntimeError) else "文件或环境检查失败，错误类型 " + type(exc).__name__
        data["error"] = message
        print(message, file=sys.stderr)
        return 1
    finally:
        if args.report:
            with args.report.open("x", encoding="utf-8") as f:
                json.dump(data, f, ensure_ascii=False, indent=2)
                f.write("\n")


if __name__ == "__main__":
    raise SystemExit(main())
