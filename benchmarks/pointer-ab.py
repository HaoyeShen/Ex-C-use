"""Local app-only timing and position check. No real user app or model service."""
import argparse
import asyncio
import base64
import io
import json
import math
import os
from pathlib import Path
import plistlib
import statistics
import subprocess
import sys
import tempfile
import time
import uuid

SOURCE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SOURCE / "src"))
from PIL import Image
from ex_c_use.config import Config
from ex_c_use.mcp import Bridge
from ex_c_use.server import Hub, listen, socket_path

CENTERS = [(x,y) for y in (48,111,170) for x in (39,116,201,280)]

def points(observation):
    image = Image.open(io.BytesIO(base64.b64decode(observation["jpeg"]))).convert("RGB")
    remaining = {(i%image.width,i//image.width) for i,(r,g,b) in enumerate(image.getdata())
                 if r>178 and g<91 and b>143}
    groups = []
    while remaining:
        root = remaining.pop()
        pending = [root]
        group = [root]
        for x,y in pending:
            for pt in ((x+1,y),(x-1,y),(x,y+1),(x,y-1)):
                if pt in remaining:
                    remaining.remove(pt)
                    pending.append(pt)
                    group.append(pt)
        if len(group) > 50:
            groups.append(tuple(round(statistics.mean(coord)) for coord in zip(*group)))
    assert len(groups) == len(CENTERS), (image.size, groups)
    groups.sort(key=lambda p:(p[1],p[0]))
    return image, [pt for i in range(0,len(groups),4) for pt in sorted(groups[i:i+4])]

async def run(binary, name, mode, output):
    with tempfile.TemporaryDirectory(prefix="ecu-point.") as temp:
        os.environ.update(HOME=temp, CFFIXED_USER_HOME=temp)
        folder = Path(temp)
        uid = "local.ex-c-use.test." + uuid.uuid4().hex
        app = folder/"PointerFixture.app"
        exe = app/"Contents/MacOS/PointerFixture"
        exe.parent.mkdir(parents=True)
        (app/"Contents/Info.plist").write_bytes(plistlib.dumps({
            "CFBundleExecutable":"PointerFixture","CFBundleIdentifier":uid,"CFBundleName":"PointerFixture",
            "CFBundlePackageType":"APPL","LSUIElement":False,"NSPrincipalClass":"NSApplication"}))
        subprocess.run(["/usr/bin/swiftc","-O",SOURCE/"app/TestSupport/PointerFixture.swift","-o",exe], check=True)
        subprocess.run(["/usr/bin/codesign","--force","--sign","-",app], check=True)
        with (folder/"events").open("w+b") as events, (output/f"{name}-ui.log").open("wb") as diagnostic:
            trigger = folder/"move"
            fixture = subprocess.Popen([exe,trigger],stdout=events,stderr=diagnostic)
            client = None
            bridge = Bridge()
            hub = Hub(Config(provider="archive-external:external",decider="local:",data_dir=temp,log_sessions=False,drive_allowed=True))
            def rows():
                return [r for line in (folder/"events").read_bytes().splitlines(keepends=True)
                        if line.endswith(b"\n") and (r:=json.loads(line)).get("n")]
            async def wait(predicate, limit=3):
                deadline=asyncio.get_running_loop().time()+limit
                while asyncio.get_running_loop().time() < deadline:
                    if value:=predicate(): return value
                    if fixture.poll() is not None or (client and client.poll() is not None):
                        raise RuntimeError("Test process exited")
                    await asyncio.sleep(.003)
                raise RuntimeError("Fixture response timed out")
            try:
                await wait(lambda: b"ready" in (folder/"events").read_bytes())
                async with listen(hub.websocket,"127.0.0.1",0,max_size=8<<20,origins=[None],compression=None,close_timeout=1) as ws:
                    port = ws.sockets[0].getsockname()[1]
                    os.environ["EX_C_USE_PORT"] = str(port)
                    async with await asyncio.start_unix_server(hub.control, socket_path(port), limit=256<<10):
                        client = subprocess.Popen([binary,"connect","--brain",f"ws://127.0.0.1:{port}",
                                                    "--target-app",uid,"--capture","app","--mode",mode,
                                                    "--drive-consent","--fps","12","--once","28"],
                                                   stdout=diagnostic,stderr=diagnostic)
                        session = await wait(lambda: next((s for s in hub.sessions if s.ring.newest()),None), 9)
                        assert session.private_capture and session.target_app==uid and session.mode==mode
                        async def frame():
                            f=await bridge.call("observe")
                            return f, *points(f)
                        first,image,coords=await frame()
                        image.save(output/f"{name}-preview.png")
                        timed=[]
                        errors=[]
                        async def clicks(coordinates, repeat):
                            for i in range(repeat*len(CENTERS)):
                                index=i%len(CENTERS)
                                x,y=coordinates[index]
                                cx,cy=CENTERS[index]
                                n=len(rows())
                                started=time.time()
                                out=await bridge.call("step",lines=[f"click {x} {y}"],after_ms=0,
                                                      intent="在隔离测试窗验证落点")
                                assert out["results"][0].endswith("(ok)"),out
                                latest=await wait(lambda: rows()[-1] if len(rows())>n else None)
                                timed.append((latest["end"]-started)*1000)
                                errors.append(max(math.hypot(latest[px]-cx,latest[py]-cy)
                                                  for px,py in [("x","y"),("up_x","up_y")]))
                        await clicks(coords,3)
                        original=session.ring.newest()
                        origin=original.meta["region"]
                        trigger.touch()
                        await wait(lambda: (r:=session.ring.newest()).meta.get("region") not in (None,origin))
                        await bridge.call("finish_control")
                        # Use a genuinely old image through the same Swift client in the
                        # isolated session. No production safety setting is changed.
                        x,y=coords[5]
                        n=len(rows())
                        session.cmd_id = "c_900000000001"
                        stale=await session.request(session.cmd_id,"computer.commands",3,cmds=[{
                            "cmd_id":"c_900000000001","line":f"click {x} {y}","mode":mode,
                            "seq":original.seq,"frame_seq":original.seq}])
                        await asyncio.sleep(.05)
                        stale_rows=rows()[n:]
                        if name=="before":
                            assert stale["ok"] and len(stale_rows)==1, (stale, stale_rows)
                        else:
                            assert stale.get("error")=="stale_target" and not stale_rows,(stale, stale_rows)
                        _,_,coords = await frame()
                        await clicks(coords,3)
                        await bridge.call("finish_control")
                        print(json.dumps({
                            "name":name,"clicks":len(timed),"within_2pt":sum(err<=2 for err in errors),
                            "max_error_pt":round(max(errors),3),"first_ms":round(timed[0],2),
                            "median_ms":round(statistics.median(timed),2),
                            "p95_ms":round(sorted(timed)[math.ceil(.95*len(timed))-1],2),
                            "old_frame_sent":bool(stale_rows),
                            "old_frame_error_pt":round(math.hypot(stale_rows[0]["x"]-116,stale_rows[0]["y"]-111),2)
                                                 if stale_rows else None,
                        },ensure_ascii=False))
            finally:
                await bridge.close()
                await hub.cancel_control()
                for proc in [client,fixture]:
                    if proc:
                        if proc.poll() is None: proc.terminate()
                        proc.wait(timeout=4)

if __name__=="__main__":
    parser = argparse.ArgumentParser(description="Compare ECU pointer accuracy in a disposable shared app.")
    parser.add_argument("client", type=Path, help="Release ecu-client binary")
    parser.add_argument("version", choices=("before", "after"))
    parser.add_argument("output", type=Path)
    parser.add_argument("--mode", choices=("background", "drive"), default="background")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    asyncio.run(run(args.client.resolve(), args.version, args.mode, args.output))
