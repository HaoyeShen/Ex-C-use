"""Exercise Live through real local WebSockets with a synthetic Mac and Gemini server."""
import argparse
import asyncio
import base64
import io
import json
import os
import struct
import sys
import tempfile
import time
from pathlib import Path

from PIL import Image
from websockets.asyncio.client import connect
from websockets.asyncio.server import serve

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[2] / "src")
parser.add_argument("--baseline", action="store_true", help="Record the older runtime without requiring the new behavior")
args = parser.parse_args()
sys.path.insert(0, str(args.source.resolve()))

from ex_c_use.config import Config
from ex_c_use.server import Hub
from ex_c_use.server.session import HEADER
from ex_c_use.providers.gemini_live import GeminiLiveSession

DARK = (25, 55, 95)
LIGHT = (200, 240, 250)
PCM = struct.pack("<960h", *(1800 if i % 120 < 60 else -1800 for i in range(960)))


def jpeg(color):
    buffer = io.BytesIO()
    Image.new("RGB", (384, 256), color).save(buffer, "JPEG")
    return buffer.getvalue()


def event(kind, **data):
    return json.dumps(dict(type=kind, ts=time.monotonic(), data=data))


def endpoint(server):
    return f"127.0.0.1:{server.sockets[0].getsockname()[1]}"


async def eventually(predicate, seconds=5.0):
    async with asyncio.timeout(seconds):
        while not predicate():
            await asyncio.sleep(.012)


async def run_live():
    frames, audio, replies = [], [], []
    ready = asyncio.get_running_loop().create_future()
    dark, light = jpeg(DARK), jpeg(LIGHT)

    async def model(ws):
        setup = json.loads(await ws.recv())["setup"]
        assert setup["model"].endswith("gemini-live-1")
        assert setup["tools"] and setup["inputAudioTranscription"] == {}
        await ws.send(json.dumps({"setupComplete": {}}))
        ready.set_result(ws)
        async for raw in ws:
            payload = json.loads(raw)
            media = payload.get("realtimeInput", {})
            if packet := media.get("audio"):
                assert packet["mimeType"] == "audio/pcm;rate=16000"
                pcm = base64.b64decode(packet["data"])
                assert len(pcm) == 1280 and pcm != bytes(len(pcm))
                audio.append(time.monotonic())
            if packet := media.get("video"):
                assert packet["mimeType"] == "image/jpeg"
                picture = base64.b64decode(packet["data"])
                assert picture in (dark, light)
                frames.append((time.monotonic(), picture == light))
            if tool := payload.get("toolResponse"):
                replies.extend(tool["functionResponses"])

    with tempfile.TemporaryDirectory(prefix="cua-live-test.") as home:
        async with serve(model, "127.0.0.1", 0) as vendor:
            cfg = Config(provider="archive-external:external", decider="local:", live_provider="gemini-live:gemini-live-1",
                         base_urls={"gemini": "http://" + endpoint(vendor)}, data_dir=home, log_sessions=False)
            hub = Hub(cfg)
            async with serve(hub.websocket, "127.0.0.1", 0) as brain:
                async with connect(f"ws://{endpoint(brain)}/v1/session") as client:
                    await client.send(event("session.create", modes=["dry-run"], mode="dry-run", capture="app",
                                            target_app="local.ex-c-use.fixture.live", platform="macos"))
                    await eventually(lambda: hub.sessions)
                    session, = hub.sessions
                    assert session.private_capture
                    await client.send(event("live.start"))
                    async with asyncio.timeout(4):
                        while (state := json.loads(await client.recv()))["type"] != "live.state":
                            pass
                    assert state["data"]["on"] is True, state
                    audio_kind = state["data"].get("audio_kind", 2)
                    assert args.baseline or audio_kind == 4
                    server = await ready

                    video_seq = 0
                    audio_seq = 0
                    sample = dark

                    async def produce():
                        nonlocal video_seq, audio_seq
                        while True:
                            audio_seq += 1
                            stamp = time.monotonic()
                            await client.send(HEADER.pack(audio_kind, stamp, audio_seq) + PCM)
                            if audio_seq % 4 == 1:
                                video_seq += 1
                                await client.send(HEADER.pack(1, stamp, video_seq) + sample)
                                await client.send(event("media.frame.meta", seq=video_seq, captured=stamp,
                                                        width=384, height=256, display=0,
                                                        region=[0, 0, 192, 128], windows=1))
                            await asyncio.sleep(.04)

                    source = asyncio.create_task(produce())
                    try:
                        await eventually(lambda: bool(audio) and bool(frames))
                        await server.send(json.dumps({"toolCall": {"functionCalls": [
                            {"id": "slow-action", "name": "act", "args": {"lines": ["press a"]}}
                        ]}}))
                        async with asyncio.timeout(5):
                            while (command := json.loads(await client.recv()))["type"] != "computer.commands":
                                assert command["type"] != "confirm.request", command
                        cmd, = command["data"]["cmds"]
                        assert cmd["mode"] == "dry-run"
                        start = time.monotonic()
                        await asyncio.sleep(2.2)  # the same screen should continue to be sampled
                        sample = light
                        await asyncio.sleep(1.4)
                        end = time.monotonic()
                        assert not replies
                        sent_video = [(t, lit) for t, lit in frames if start <= t <= end]
                        sent_audio = [t for t in audio if start <= t <= end]
                        await client.send(event("computer.command.results", results=[dict(
                            cmd_id=cmd["cmd_id"], ok=True, at=end,
                        )]))
                        await eventually(lambda: bool(replies))
                        assert replies[0]["id"] == "slow-action" and replies[0]["response"]["ok"]

                        # Mask holds stop pixels, even while audio still arrives.
                        await client.send(event("client.state", frames_held="fixture privacy hold"))
                        await eventually(lambda: session.frames_held is not None)
                        privacy_start = time.monotonic()
                        sample = dark
                        await asyncio.sleep(1.3)
                        assert not [t for t, _ in frames if t > privacy_start]
                        assert len([t for t in audio if t > privacy_start]) >= 15
                        await client.send(event("client.state"))
                        if not args.baseline:
                            await eventually(lambda: frames[-1][0] > privacy_start and frames[-1][1] is False)
                    finally:
                        source.cancel()
                        await asyncio.gather(source, return_exceptions=True)
                        await client.send(event("live.stop"))
                        async with asyncio.timeout(4):
                            while (state := json.loads(await client.recv()))["type"] != "live.state":
                                pass
                        assert state["data"]["on"] is False
                    if audio_kind == 4:
                        before = len(audio)
                        stamp = time.monotonic()
                        # Send the late packet and then a marker on the same connection.
                        await client.send(HEADER.pack(4, stamp, audio_seq + 1) + PCM)
                        await client.send(event("client.state", marker="after-live"))
                        await eventually(lambda: session.state.get("marker") == "after-live")
                        assert not session.audio and len(audio) == before

    assert len(sent_audio) >= 50 and any(lit for _, lit in sent_video)
    if not args.baseline:
        assert len(sent_video) >= 3 and sum(not lit for _, lit in sent_video) >= 2, sent_video
    print(json.dumps(dict(action_ms=round((end-start)*1000, 1), frames_during_action=len(sent_video),
                          unchanged_frames=sum(not lit for _, lit in sent_video),
                          changed_frames=sum(lit for _, lit in sent_video), audio_chunks_during_action=len(sent_audio),
                          privacy_pass=True, late_live_pcm_separated=audio_kind == 4)))


async def stop_during_setup():
    entered = asyncio.Event()
    closed = asyncio.Event()

    async def model(ws):
        await ws.recv()
        entered.set()
        await ws.wait_closed()
        closed.set()

    with tempfile.TemporaryDirectory(prefix="cua-live-stop.") as home:
        async with serve(model, "127.0.0.1", 0) as vendor:
            cfg = Config(provider="archive-external:external", decider="local:", live_provider="gemini-live:gemini-live-1",
                         base_urls={"gemini": "http://" + endpoint(vendor)}, data_dir=home, log_sessions=False)
            hub = Hub(cfg)
            async with serve(hub.websocket, "127.0.0.1", 0) as brain:
                async with connect(f"ws://{endpoint(brain)}/v1/session") as client:
                    await client.send(event("session.create", mode="dry-run", modes=["dry-run"]))
                    await client.send(event("live.start"))
                    async with asyncio.timeout(3):
                        await entered.wait()
                        await client.send(event("live.stop"))
                        while (state := json.loads(await client.recv()))["type"] != "live.state":
                            pass
                        assert not state["data"]["on"]
                        await closed.wait()
                    session, = hub.sessions
                    assert session.live is None and session.live_start_task is None
    print("PASS stop interrupts setup before a stream starts")


async def hold_at_write_lock():
    writes = []

    class Capture:
        async def send(self, contents):
            writes.append(contents)

    vendor = GeminiLiveSession(model="gemini-live-1", api_key="fixture-key")
    vendor._ws = Capture()
    allowed = True
    async with vendor._send_lock:
        pending = asyncio.create_task(vendor._send_json({"realtimeInput": {"video": {}}}, allowed=lambda: allowed))
        await asyncio.sleep(0)
        allowed = False
    assert not await pending and not writes
    print("PASS privacy rechecked at provider write")


async def main():
    os.environ["GEMINI_API_KEY"] = "synthetic-local-key"
    os.environ.pop("EX_C_USE_GEMINI_BASE_URL", None)
    await run_live()
    if not args.baseline:
        await stop_during_setup()
        await hold_at_write_lock()


if __name__ == "__main__":
    asyncio.run(main())
