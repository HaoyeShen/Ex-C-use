"""Exercise real, process-targeted drags on a disposable AppKit test pad.

Run with the packaged Python and -I -B. Uses no harness profile or model.
Only this process's own fixture receives input. The display is never shared.
"""
import asyncio
import json
import os
import plistlib
import statistics
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path

APP = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(APP.parent / "src"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ecu_test_bridge import Bridge
from ex_c_use.config import Config
from ex_c_use.server import Hub, listen, socket_path


async def exercise(home, fixture, bundle, binary, enabled, hz, samples):
    env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin", HOME=str(home), CFFIXED_USER_HOME=str(home))
    cfg = Config(provider="archive-external:external", decider="local:", data_dir=str(home), log_sessions=False)
    hub = Hub(cfg)
    bridge = Bridge()
    log = home / "drag.jsonl"
    processes = []
    with log.open("wb") as output, (home / "session.log").open("wb") as diagnostic:
        try:
            processes.append(subprocess.Popen([str(fixture), str(hz or 60)], env=env, stdout=output,
                                              stderr=diagnostic))
            async with listen(hub.websocket, "127.0.0.1", 0, max_size=8 << 20, origins=[None],
                              compression=None) as ws:
                port = ws.sockets[0].getsockname()[1]
                os.environ["EX_C_USE_PORT"] = str(port)
                server = await asyncio.start_unix_server(hub.control, socket_path(port), limit=256 << 10)
                async with server:
                    async with asyncio.timeout(8):
                        center = ""
                        while not center:
                            if processes[0].poll() is not None:
                                raise RuntimeError("Fixture exited")
                            await asyncio.sleep(.1)
                            reply = subprocess.run([binary, "locate", "--app", bundle, "--id", "drag-pad",
                                                    "--in-app-frame"], capture_output=True, text=True, env=env, timeout=3)
                            if reply.returncode == 0:
                                center = reply.stdout.strip()
                    x, y = map(int, center.split())
                    assert 280 < x < 360 and 75 < y < 220, "Expected the isolated canvas"
                    processes.append(subprocess.Popen(
                        [binary, "connect", "--brain", f"ws://127.0.0.1:{port}", "--target-app", bundle,
                         "--capture", "app", "--mode", "background", "--fps", "4", "--game-mode",
                         "on" if enabled else "off", "--overlay", "--once", "30"],
                        env=env, stdout=diagnostic, stderr=diagnostic))
                    try:
                        async with asyncio.timeout(10):
                            while not hub.sessions or not next(iter(hub.sessions)).ring.newest():
                                if processes[-1].poll() is not None:
                                    raise RuntimeError("Test client stopped")
                                await asyncio.sleep(.02)
                        session, = hub.sessions
                        if not session.private_capture or session.target_app != bundle or session.mode != "background":
                            raise RuntimeError("A dedicated app-only background session is required")
                        image = await bridge.call("observe")
                        assert 620 <= image["width"] <= 675 and 165 <= image["height"] <= 275
                        records = []
                        for i in range(samples):
                            dx = (180 + 10 * (i % 5)) * (1 if i % 2 == 0 else -1)
                            start = time.time()
                            result = await bridge.call("step", lines=[f"drag {x-dx} {y} {x+dx} {y}"],
                                                       after_ms=0, drag_hz=hz, intent="核对测试滑块的目标位置")
                            assert result["results"][0].endswith("(ok)"), result["results"]
                            async with asyncio.timeout(1):
                                while True:
                                    lines = log.read_bytes()
                                    if lines.endswith(b"\n") and lines.count(b"\n") > i:
                                        break
                                    await asyncio.sleep(.001)
                            row = json.loads(lines.splitlines()[-1])
                            assert row["n"] == i+1 and row["endpoint"] and abs(row["to"]-row["from"]-dx) < 1
                            row["total"] = (row["end"]-start)*1000
                            records.append(row)
                        assert session.control_channel is not None
                        assert (await bridge.call("finish_control"))["completed"]
                        assert session.control_channel is None
                        print("mode", "on" if enabled else "off", "drag_hz", hz, "received", len(records),
                              "both ticks", sum(r["sampled"] for r in records),
                              "median ms", round(statistics.median(r["total"] for r in records), 2))
                    finally:
                        await bridge.close()
                        await hub.cancel_control()
                        # Close the only test client before closing its server.
                        if processes[-1].poll() is None:
                            processes[-1].terminate()
        finally:
            for p in reversed(processes):
                if p.poll() is None:
                    p.terminate()
                p.wait(timeout=4)


async def main():
    if sys.platform != "darwin":
        raise SystemExit("Requires macOS")
    binary = APP / ".build/release/ecu-client"
    if not binary.is_file():
        raise SystemExit("Build ecu-client in release mode before running this test")
    with tempfile.TemporaryDirectory(prefix="cua-drag.", dir="/tmp") as temp:
        home = Path(temp)
        os.environ.update(HOME=temp, CFFIXED_USER_HOME=temp)
        bundle = "local.ex-c-use.test." + uuid.uuid4().hex
        app = home / "DragKit.app"
        fixture = app / "Contents/MacOS/DragKit"
        fixture.parent.mkdir(parents=True)
        (app / "Contents/Info.plist").write_bytes(plistlib.dumps(dict(
            CFBundleExecutable="DragKit", CFBundleIdentifier=bundle, CFBundlePackageType="APPL",
            CFBundleName="DragKit", NSPrincipalClass="NSApplication", LSUIElement=True)))
        subprocess.run(["swiftc", "-O", APP / "TestSupport/DragFixture.swift", "-o", fixture], check=True)
        subprocess.run(["/usr/bin/codesign", "--force", "--sign", "-", app], check=True)
        for enabled, hz, n in [(True, 0, 40), (True, 60, 30), (True, 120, 30), (False, 0, 8)]:
            await exercise(home, fixture, bundle, binary, enabled, hz, n)


if __name__ == "__main__":
    asyncio.run(main())
