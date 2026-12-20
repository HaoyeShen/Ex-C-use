"""Compare two Release ecu-client builds using an isolated AppKit window and MCP stdio."""
import argparse
import asyncio
import base64
import csv
import io
import json
import os
import plistlib
import re
import subprocess
import sys
import tempfile
import time
import uuid
from contextlib import contextmanager
from pathlib import Path

from PIL import Image
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "app/scripts"))
from ecu_test_bridge import HUB, MCP, native_hub, test_env


CONTROLS = ("standard", "custom", "nested", "pixel", "panel")
ACK = re.compile(rb"^ACK (\w+) .*? time=(\d+\.\d+)$", re.M)


@contextmanager
def launched(args, env, output):
    proc = subprocess.Popen(args, env=env, stdout=output, stderr=output)
    try:
        yield proc
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(3)
            except subprocess.TimeoutExpired:
                proc.kill()
        proc.wait()


def make_fixture(root, bundle):
    app = root / "CaptureFixture.app"
    exe = app / "Contents/MacOS/Fixture"
    exe.parent.mkdir(parents=True)
    (app / "Contents/Info.plist").write_bytes(plistlib.dumps(dict(
        CFBundleExecutable="Fixture", CFBundleIdentifier=bundle, CFBundleName="CaptureFixture",
        CFBundlePackageType="APPL", LSUIElement=True, NSPrincipalClass="NSApplication")))
    subprocess.run(["swiftc", "-O", ROOT / "app/TestSupport/ControlFixture.swift", "-o", exe], check=True)
    subprocess.run(["codesign", "--force", "--sign", "-", app], check=True)
    return exe


def indicator(content):
    if len(content) != 2 or content[1]["type"] != "image":
        return None
    with Image.open(io.BytesIO(base64.b64decode(content[1]["data"]))) as jpeg:
        assert 500 <= jpeg.width <= 760 and 300 <= jpeg.height <= 560, jpeg.size
        _, g, b = jpeg.convert("RGB").getpixel((jpeg.width // 2, round(jpeg.height * .70)))
        return "green" if g > b + 35 else "indigo" if b > g + 35 else None


async def call(client, tool, **args):
    response = client.reply(client.start(tool, **args))
    if response.get("isError"):
        raise RuntimeError(response["content"][0]["text"])
    return json.loads(response["content"][0]["text"]), response["content"]


async def exercise(root, fixture, bundle, binary, label, block, laps):
    env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin", HOME=str(root), CFFIXED_USER_HOME=str(root))
    events = root / "fixture.log"
    with events.open("wb") as log, (root / "native.log").open("wb") as native:
        with launched([fixture], env, log) as target:
            async with asyncio.timeout(6):
                while b"windows normal=" not in events.read_bytes():
                    if target.poll() is not None:
                        raise RuntimeError("AppKit fixture exited")
                    await asyncio.sleep(.012)
            coordinates = {}
            for name in CONTROLS:
                located = subprocess.run(
                    [binary, "locate", "--app", bundle, "--id", name, "--in-app-frame"],
                    env=env, capture_output=True, text=True, check=True, timeout=4).stdout.strip()
                if not re.fullmatch(r"\d+ \d+", located):
                    raise RuntimeError("Expected coordinates in the AppKit fixture")
                coordinates[name] = located

            with native_hub() as (port, endpoint):
                home = endpoint.parents[1]
                mcp_env = dict(test_env(home), EX_C_USE_PORT=str(port))
                with subprocess.Popen([HUB.with_name("ecu-mcp"), "--client", "fixture"],
                                      env=mcp_env, cwd=home, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
                    client = MCP(proc)
                    try:
                        client.reply(client.request("initialize", dict(protocolVersion="2025-03-26",
                            capabilities={}, clientInfo=dict(name="fixture", version="1"))))
                        client.request("notifications/initialized")
                        start = time.perf_counter()
                        command = [binary, "connect", "--brain", f"ws://127.0.0.1:{port}",
                                   "--target-app", bundle, "--mode", "background", "--capture", "app",
                                   "--fps", "4", "--game-mode", "on", "--overlay", "--once", "55"]
                        with launched(command, env, native) as controller:
                            async with asyncio.timeout(9):
                                while controller.poll() is None:
                                    try:
                                        info, first = await call(client, "observe")
                                        break
                                    except RuntimeError:
                                        await asyncio.sleep(.01)
                                else:
                                    raise RuntimeError("测试客户端已退出")
                                if info.get("capture") != "app" or info.get("mode") != "background":
                                    raise RuntimeError("只允许后台模式的应用共享测试。")
                            startup = 1000 * (time.perf_counter() - start)
                            assert indicator(first) == "indigo"
                            records = []
                            for index, name in enumerate(CONTROLS * laps):
                                start_wall = time.time()
                                start = time.perf_counter()
                                result, content = await call(client, "step", lines=["click " + coordinates[name]],
                                                             after_ms=400, intent="核对测试按钮的画面反馈")
                                returned = 1000 * (time.perf_counter() - start)
                                wanted = "green" if index % 2 == 0 else "indigo"
                                acks = ACK.findall(events.read_bytes())
                                if len(acks) != index + 1:
                                    async with asyncio.timeout(1):
                                        while len(acks) < index + 1:
                                            await asyncio.sleep(.001)
                                            acks = ACK.findall(events.read_bytes())
                                # A single distinct callback for each command, in order.
                                assert len(acks) == index + 1 and acks[-1][0].decode() == name
                                assert result["results"][0].endswith("(ok)")
                                correct = indicator(content) == wanted
                                verified = correct
                                seq = result.get("seq")
                                deadline = time.perf_counter() + .4
                                while not verified and time.perf_counter() < deadline:
                                    # A fresh frame can still show the prior visual state.
                                    # Observe again without posting another click.
                                    await asyncio.sleep(.008)
                                    observed, image = await call(client, "observe", if_seq=seq)
                                    verified = indicator(image) == wanted
                                    seq = observed["seq"]
                                verified_ms = returned if correct else 1000 * (time.perf_counter() - start)
                                records.append(dict(
                                    build=label, block=block, index=index, control=name,
                                    first_observe_ms=round(startup, 4) if index == 0 else "",
                                    target_ms=round(1000 * (float(acks[-1][1]) - start_wall), 4),
                                    return_ms=round(returned, 4), correct=int(correct),
                                    verified_ms=round(verified_ms, 4), verified=int(verified),
                                    bytes=len(base64.b64decode(content[1]["data"])) if len(content) == 2 else 0,
                                ))
                            stopped, _ = await call(client, "stop", completed=True)
                            assert stopped["completed"]
                            return records
                    finally:
                        proc.stdin.close()
                        try:
                            proc.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            proc.kill()
                            raise


async def main(args):
    if sys.platform != "darwin":
        raise SystemExit("Requires macOS with existing Accessibility and Screen Recording permissions")
    before, after = args.before.resolve(strict=True), args.after.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="cuab.", dir="/tmp") as temp:
        bundle = "local.ex-c-use.benchmark." + uuid.uuid4().hex
        root = Path(temp)
        fixture = make_fixture(root, bundle)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with args.output.open("x", newline="", encoding="utf-8") as file:
            writer = None
            for block, (label, binary) in enumerate([("1.1", before), ("1.1.1", after),
                                                     ("1.1.1", after), ("1.1", before)] * args.cycles, 1):
                run = root / str(block)
                run.mkdir()
                os.environ["HOME"] = str(run)
                records = await exercise(run, fixture, bundle, binary, label, block, args.laps)
                if writer is None:
                    writer = csv.DictWriter(file, fieldnames=list(records[0]))
                    writer.writeheader()
                writer.writerows(records)
                file.flush()
                print(label, "block", block, "first observe", records[0]["first_observe_ms"], "ms",
                      "first correct", sum(r["correct"] for r in records), "/", len(records),
                      "verified", sum(r["verified"] for r in records), "/", len(records), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cycles", type=int, default=4, help="ABBA cycles, with a cold client per block")
    parser.add_argument("--laps", type=int, default=5, help="rounds of the five buttons per block")
    args = parser.parse_args()
    if args.cycles <= 0 or args.laps <= 0:
        parser.error("cycles and laps must be positive")
    asyncio.run(main(args))
