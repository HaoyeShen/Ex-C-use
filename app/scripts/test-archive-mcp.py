"""Offline end-to-end test. Use the packaged Python with -I -B. No real I/O or model."""
import asyncio
import io
import json
import os
import statistics
import sys
import tempfile
import time
from pathlib import Path

BASE = Path(__file__).resolve().parents[2] / "src"
sys.path.insert(0, str(BASE))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from PIL import Image
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client
from ecu_test_bridge import Bridge, ecu_mcp_binary
from ex_c_use.config import Config
from ex_c_use.control_path import active_socket, published_endpoint
from ex_c_use.server import Hub, Session, socket_path
from ex_c_use.types import Frame


class Synthetic:
    async def send(self, *args):
        pass


def jpeg(colour):
    buf = io.BytesIO()
    im = Image.new("RGB", (1280, 720), colour)
    im.save(buf, "JPEG")
    return im.size, buf.getvalue()


async def main():
    # A short name keeps the local control socket within macOS sockaddr_un.
    with tempfile.TemporaryDirectory(prefix="c-use.") as tmp:
        os.environ["HOME"] = tmp
        os.environ.pop("EX_C_USE_PORT", None)
        alternate=socket_path(18767)
        async with await asyncio.start_unix_server(lambda r,w: w.close(),alternate):
            with published_endpoint(alternate,18767,attached=True):
                assert active_socket()==alternate
                os.environ["EX_C_USE_PORT"]="18769"
                assert active_socket()==socket_path(18769)
                del os.environ["EX_C_USE_PORT"]
        assert active_socket()==socket_path(18765)
        cfg = Config(provider="fake:demo", decider="local:", risk_check="off", data_dir=tmp, log_sessions=False)
        hub, sess = Hub(cfg), Session(cfg, Synthetic())
        hub.sessions.add(sess)
        frames = [jpeg(c) for c in ("#7ED7FF", "#E8F6FF")]
        seq = 0
        sent = []
        behavior = "normal"

        def push(captured, color=0):
            nonlocal seq
            seq += 1
            (width, height), data = frames[color]
            return sess.ring.push(Frame(data, width, height, sess.clock.now(),
                 meta={"captured": captured, "client_ts": captured + .001}), seq=seq)

        push(0)

        async def request(key, kind, timeout, **data):
            assert kind == "computer.commands", kind
            sent.append(data["cmds"][0])
            stamp = float(len(sent))
            if behavior == "normal":
                push(stamp + .001, len(sent) % 2)
            elif behavior == "late":
                push(stamp - .01)
                def after():
                    f = push(stamp+.02, 1)
                    del f.meta["captured"]
                    def meta():
                        f.meta["captured"] = stamp+.02
                        sess.ring.notify()
                    asyncio.get_running_loop().call_later(.006, meta)
                asyncio.get_running_loop().call_later(.008, after)
            elif behavior == "unchanged":
                current = sess.ring.newest()
                color = 0 if current.jpeg == frames[0][1] else 1
                push(stamp + .001, color)
            elif behavior == "hold":
                sess.note_frames_held("privacy")
            elif behavior == "error":
                return dict(ok=False, error="disabled")
            return dict(ok=True, at=stamp)

        sess.request = request
        socket = await asyncio.start_unix_server(hub.control, str(socket_path(18765)), limit=256 << 10)
        params = StdioServerParameters(command=ecu_mcp_binary(), args=["--client", "test"],
                                      env={"HOME":tmp,"EX_C_USE_PORT":"18765"})
        async with socket, stdio_client(params) as (r,w), ClientSession(r,w) as client:
            init = await client.initialize()
            assert "ex_c_use_step" in init.instructions
            tools = await client.list_tools()
            assert len(tools.tools) == 14
            async def call(name, expect_error=False, **kwargs):
                out = await client.call_tool("ex_c_use_" + name, kwargs)
                assert out.isError == expect_error, str(out.content)[:160]
                return out.content
            def read(content):
                return json.loads(content[0].text)

            image = await call("observe")
            assert len(image) == 2 and read(image)["width"] == 1280
            first = read(image)["seq"]
            push(.1)
            unchanged = await call("observe", if_seq=first)
            assert len(unchanged) == 1 and read(unchanged)["unchanged"]
            print("Exact repeat skipped", len(image[1].data), "base64 bytes")
            cmd = ["click 100 144"]
            stale = await call("step", True, lines=cmd, expected_seq=first)
            assert "stale_frame" in stale[0].text and not sent
            invalid = await call("step", True, lines=[], after_ms=10)
            assert not sent
            behavior = "late"
            out = await call("step", lines=cmd, expected_seq=seq)
            assert len(sent)==1 and sent[0]["feedback_frame"] and len(out)==2 and read(out)["seq"]==4
            behavior = "silent"
            out = await call("step", lines=cmd, after_ms=25)
            assert len(sent)==2 and not read(out)["fresh_frame"] and len(out)==1
            behavior = "hold"
            out = await call("step", lines=cmd)
            assert len(sent)==3 and not read(out)["fresh_frame"]
            await call("observe",True)
            await call("step",True,lines=cmd)
            assert len(sent)==3
            sess.note_frames_held(None)
            push(3.5).meta["hold_generation"]=sess._frame_generation
            behavior = "normal"
            sess._frame_hold = None  # new, already recovered fixture
            behavior = "unchanged"
            start = len(sent)
            gestures = ["scroll 100 144 0 120", "drag 120 160 120 100", "scroll 110 144 0 120"] * 2
            for line in gestures:
                out = await call("step", lines=[line], after_ms=20)
                assert read(out)["fresh_frame"] and not read(out)["changed"]
            assert [command["line"] for command in sent[start:]] == gestures
            await call("step", lines=cmd, after_ms=20)
            behavior = "normal"
            print("All six MCP gestures and the following click run on identical feedback images")
            before_rounds = len(sent)
            times = ([], [])
            rounds = 55
            for i in range(rounds):
                start = time.perf_counter()
                await call("act", lines=cmd)
                assert not sent[-1].get("feedback_frame")
                assert len(await call("observe"))==2
                split = time.perf_counter()
                combined = await call("step", lines=cmd, expected_seq=seq)
                end = time.perf_counter()
                assert len(combined)==2 and read(combined)["fresh_frame"]
                if i>=5:
                    times[0].append((split-start)*1000)
                    times[1].append((end-split)*1000)
            assert len(sent) == before_rounds + 2 * rounds
            for title, values in zip(("act + observe", "step"),times):
                print(title, "50 samples p50=%.3fms p95=%.3fms" %
                    (statistics.median(values),statistics.quantiles(values,n=20)[18]))
            # A paused session cannot reuse the last frame. A still screen
            # can request an immediate new one without disabling any holds.
            original_emit=sess.emit
            refresh=[]
            async def refresh_frame(kind,**data):
                if kind=="media.frame.refresh":
                    refresh.append(kind)
                    push(10).meta["hold_generation"]=sess._frame_generation
                await original_emit(kind,**data)
            sess.emit=refresh_frame
            sess.fresh_after=sess.clock.now()
            cfg.provider="archive-external:external"
            previous=seq
            result=read(await call("observe"))
            assert result["seq"]>previous and result["planner"]=="client" and len(refresh)==1
            blocked=await call("run_task",True,text="请规划一项本地演练")
            assert "step" in blocked[0].text and not sess.current
            print("PASS moved port, refresh after stop, external client mode")
            # The captured pixels and replies are synthetic. No input backend
            # runs. Only a real acting mode may acquire the control notice.
            assert sess.control_channel is None
            labels = []
            async def watch_labels(kind, **data):
                if kind == "computer.label.updated":
                    labels.append(data)
                await original_emit(kind, **data)
            sess.emit = watch_labels
            sess.modes.add("background")
            sess.mode = "background"
            sess.target_app = "local.ex-c-use.dragqa"
            sess.capture_mode = "app"
            assert await call("observe") and sess.control_channel is None
            drag = ["drag 100 100 420 175"]
            count = len(sent)
            for bad in (1, 23, 241, -2):
                await call("step", True, lines=drag, drag_hz=bad, after_ms=0)
            assert len(sent) == count
            await call("step", lines=drag, drag_hz=60, after_ms=0, intent="核对滑块终点")
            assert sent[-1]["drag_hz"] == 60 and sent[-1]["activity"]["intent"] == "核对滑块终点"
            owner = sess.control_channel
            assert owner is not None and labels[-1] == {"label":"Listening", "control_active":True}
            await call("observe")
            await call("keys", keys=["w"])
            assert sess.control_channel is owner and "drag_hz" not in sent[-1]
            await call("sequence", actions=[{"frame":0, "line":drag[0]}], drag_hz=120)
            assert sent[-1]["drag_hz"] == 120 and sent[-1]["cue"]["offset_us"] == 0
            assert sess.control_channel is owner
            other = Bridge()
            # A second client cannot finish the active one, including after
            # a failed stale input that has established a separate stream.
            try:
                await other.call("step", lines=drag, expected_seq=0, after_ms=0)
            except ValueError as e:
                assert "stale_frame" in str(e)
            else:
                raise AssertionError("stale action was not refused")
            assert not (await other.call("finish_control"))["completed"]
            assert sess.control_channel is owner
            assert read(await call("stop", completed=True))["completed"]
            assert sess.control_channel is None and labels[-1] == {"label":"Listening"}
            assert not read(await call("stop", completed=True))["completed"]
            # Dropped feedback is recovered by asking for pixels, never by
            # posting a second input. A client that stays silent times out.
            behavior = "silent"
            count = len(sent)
            refresh.clear()
            async def dropped_picture(kind, **data):
                if kind == "media.frame.refresh":
                    refresh.append(kind)
                    if len(refresh) == 1:
                        push(float(len(sent)) + .100, 1)
                await watch_labels(kind, **data)
            sess.emit = dropped_picture
            got = read(await call("step", lines=cmd, after_ms=180))
            assert got["fresh_frame"] and len(sent) == count+1 and len(refresh) == 1
            silent = read(await call("step", lines=cmd, after_ms=95))
            assert not silent["fresh_frame"] and len(sent) == count+2 and len(refresh) == 2
            await call("stop", completed=True)
            behavior = "normal"
            sess.emit = watch_labels
            print("PASS dropped feedback requested once, no repeated action, bounded timeout")
            await other.call("step", lines=drag, after_ms=0)
            assert sess.control_channel is not None and "drag_hz" not in sent[-1]
            await other.close()
            async with asyncio.timeout(1):
                while sess.control_channel is not None:
                    await asyncio.sleep(0)
            assert labels[-1] == {"label":"Listening"}
            await call("step", lines=drag, after_ms=0)
            await sess.call("set_mode", mode="dry-run")
            assert sess.control_channel is None
            await sess.call("set_mode", mode="background")
            await call("act", lines=drag)
            assert sess.control_channel is not None
            assert read(await call("stop"))["stopped"]
            assert sess.control_channel is None and labels[-1] == {"label":"Paused"}
            print("PASS continuous control, per-client ownership, drag rates, keys, EOF, mode switch and stop")
            hub.sessions.clear()
            assert len(await call("observe",True)) == 1
            print("PASS stdio, 14 tools, stale, delayed metadata, timeout, privacy, no repeats, disconnected")
            await sess.close()

if __name__=="__main__":
    asyncio.run(main())
