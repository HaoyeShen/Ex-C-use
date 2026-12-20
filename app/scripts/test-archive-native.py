"""Exercise native-window MCP discovery with a fully synthetic client.

Run with the bundled Python and ``-I -B``. No actual app, screen, Keychain,
model or remote network is used. The MCP subprocess, control socket, frame,
window list, AX reply and input acknowledgements all live in a temporary home.
"""
import asyncio
import io
import json
import os
import sys
import tempfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[2] / "src"
sys.path.insert(0, str(SOURCE))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ecu_test_bridge import ecu_mcp_binary

from PIL import Image
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client
from websockets.asyncio.client import connect
from websockets.asyncio.server import serve
from ex_c_use.config import Config
from ex_c_use.control_path import socket_path
from ex_c_use.server import Hub, Session
from ex_c_use.types import Frame


class SyntheticWire:
    """The dummy Swift client sends no events and exposes no real computer."""
    async def send(self, *args):
        pass


FIRST = {"id": 101, "app": "Fixture One", "app_id": "local.fixture.one",
         "title": "Sample window", "bounds": [10, 10, 550, 400]}
SECOND = {"id": 202, "app": "Fixture Two", "app_id": "local.fixture.two",
          "title": "Other window", "bounds": [610, 10, 550, 400]}
PASSWORD = "synthetic-password-never-expose"


def jpeg():
    memory = io.BytesIO()
    Image.new("RGB", (1280, 720), "#e6f4ff").save(memory, "JPEG")
    return memory.getvalue()


async def real_websocket_round_trip(cfg):
    """Keep the real request/emit path and use an actual loopback WebSocket.

    The client replies only with synthetic data; neither app nor screen is
    accessed. In particular, the payload's ``kind`` must not conflict with
    the event-type argument to either request() or emit().
    """
    outcome = asyncio.get_running_loop().create_future()

    async def endpoint(ws):
        session = Session(cfg, ws)
        session.capabilities.add("native.accessibility")
        now = session.clock.now()
        session.ring.push(Frame(jpeg(), 1280, 720, now,
            meta={"captured": now, "client_ts": now, "hold_generation": 0}), seq=17)

        async def read_replies():
            async for message in ws:
                await session.receive(message)

        reader = asyncio.create_task(read_replies())
        try:
            windows = await session.native_access()
            controls = await session.native_access(window_id=101)
            outcome.set_result((windows, controls))
        except Exception as exc:
            if not outcome.done():
                outcome.set_exception(exc)
        finally:
            reader.cancel()
            await asyncio.gather(reader, return_exceptions=True)
            await session.close()

    async with serve(endpoint, "127.0.0.1", 0) as server:
        port = server.sockets[0].getsockname()[1]
        async with connect(f"ws://127.0.0.1:{port}") as client:
            for kind in ("native_windows", "native_controls"):
                async with asyncio.timeout(3):
                    event = json.loads(await client.recv())
                assert event["type"] == "ax.query", event
                data = event["data"]
                assert data["kind"] == kind and data["frame_seq"] == 17, event
                assert isinstance(data["query_id"], str) and data["query_id"]
                reply = {"query_id": data["query_id"], "frame": [1280, 720]}
                if kind == "native_windows":
                    assert "window_id" not in data
                    reply["native_windows"] = [FIRST]
                else:
                    assert data["window_id"] == 101
                    reply.update(selected_window=FIRST,
                        native_table={"table": "wire-table", "frame_seq": 17,
                                      "frame": [1280, 720], "elements": [
                                          {"n": 1, "role": "AXButton", "title": "Wire button",
                                           "x": 120, "y": 120, "w": 80, "h": 30}]})
                await client.send(json.dumps({"type": "ax.result", "data": reply}))
            async with asyncio.timeout(3):
                windows, controls = await outcome
            assert windows["windows"] == [FIRST]
            assert controls["window"] == FIRST and controls["table"] == "wire-table"
            assert controls["elements"][0]["title"] == "Wire button"
    print("PASS real WebSocket native query kind and correlated response")


async def main():
    with tempfile.TemporaryDirectory(prefix="cua-native.") as scratch:
        # socket_path resolves from the process HOME. No real profile or
        # existing app endpoint is touched, including by the MCP subprocess.
        os.environ["HOME"] = scratch
        os.environ["EX_C_USE_PORT"] = "18765"
        cfg = Config(provider="archive-external:external", decider="local:",
                     risk_check="off", data_dir=scratch, log_sessions=False)
        await real_websocket_round_trip(cfg)
        hub, session = Hub(cfg), Session(cfg, SyntheticWire())
        hub.sessions.add(session)
        session.modes.update({"background", "dry-run"})
        session.mode = "background"
        session.platform = "macos"
        session.capabilities.update({"ax.query", "ax.elements", "native.accessibility"})
        sent, queries = [], []
        inject_secure = False
        deny_access = False
        lie_about_window = False
        table_version = 0
        pause_query = None
        query_started = asyncio.Event()
        seq = 0

        def push():
            nonlocal seq
            seq += 1
            now = session.clock.now()
            return session.ring.push(Frame(jpeg(), 1280, 720, now,
                meta={"captured": now, "client_ts": now,
                      "hold_generation": session._frame_generation}), seq=seq)

        push()

        async def request(key, event_type, timeout, **data):
            nonlocal pause_query, table_version
            if event_type == "ax.query":
                kind, window_id = data.get("kind"), data.get("window_id")
                queries.append((kind, window_id))
                assert data.get("frame_seq") == seq, data
                if pause_query is not None:
                    query_started.set()
                    await pause_query.wait()
                    pause_query = None
                if deny_access:
                    return {"query_id": key, "native_error": "Accessibility permission denied"}
                if kind == "native_windows":
                    values = [FIRST] if session.private_capture else [FIRST, SECOND]
                    return {"query_id": key, "native_windows": values, "frame": [1280, 720]}
                assert kind == "native_controls", data
                allowed = {101: FIRST} if session.private_capture else {101: FIRST, 202: SECOND}
                if window_id not in allowed:
                    return {"query_id": key, "native_error": "window unavailable"}
                # Each window uses its own table identity, even though both
                # happen to have an element numbered #1.
                table_version += 1
                table_id = f"fixture-{window_id}-{seq}-{table_version}"
                elements = [
                    {"n": 1, "role": "AXButton", "title": "Search",
                     "x": 120, "y": 120, "w": 80, "h": 30},
                    {"n": 2, "role": "AXButton", "title": "Disabled",
                     "x": 220, "y": 120, "w": 80, "h": 30, "enabled": False},
                    {"n": 3, "role": "AXTextField", "title": "Find",
                     "x": 120, "y": 170, "w": 180, "h": 30},
                ]
                if inject_secure:
                    # Defense in depth at the protocol boundary. A faulty
                    # client must not leak a protected role's value.
                    elements.append({"n": 4, "role": "AXSecureTextField", "title": "Password",
                                     "value": PASSWORD, "x": 120, "y": 220, "w": 180, "h": 30})
                selected = SECOND if lie_about_window else allowed[window_id]
                return {"query_id": key, "frame": [1280, 720],
                        "selected_window": selected,
                        "native_table": {"table": table_id, "frame_seq": seq,
                                         "frame": [1280, 720], "elements": elements}}
            if event_type == "computer.commands":
                sent.append(data["cmds"][0])
                return {"ok": True, "at": session.clock.now()}
            raise AssertionError(f"unexpected event {event_type}: {data}")

        session.request = request
        sock = await asyncio.start_unix_server(hub.control, str(socket_path(18765)), limit=256 << 10)
        params = StdioServerParameters(command=ecu_mcp_binary(), args=["--client", "test"],
                                       env={"HOME": scratch, "EX_C_USE_PORT": "18765"})
        try:
            async with sock, stdio_client(params) as (reader, writer), ClientSession(reader, writer) as client:
                await client.initialize()
                names = {tool.name for tool in (await client.list_tools()).tools}
                assert {"ex_c_use_windows", "ex_c_use_controls", "ex_c_use_step"} <= names, names

                async def call(name, *, error=False, **kwargs):
                    async with asyncio.timeout(6):
                        result = await client.call_tool("ex_c_use_" + name, kwargs)
                    assert bool(result.isError) == error, (name, kwargs, result.content)
                    if error:
                        return result
                    assert len(result.content) == 1 and result.content[0].type == "text"
                    return json.loads(result.content[0].text)

                # Older clients lack the native capability. Neither an old
                # client nor a client denied Accessibility permission may
                # produce a window or controls list.
                session.capabilities.remove("native.accessibility")
                await call("windows", error=True)
                await call("controls", error=True, window_id=101)
                assert not queries and not sent
                session.capabilities.add("native.accessibility")
                deny_access = True
                denied = await call("windows", error=True)
                assert "Accessibility permission denied" in str(denied.content)
                denied = await call("controls", error=True, window_id=101)
                assert "Accessibility permission denied" in str(denied.content)
                assert not sent
                deny_access = False
                print("PASS unsupported client and denied accessibility permission")

                # Full-screen sharing exposes the two simulated on-screen
                # windows and their frame-relative bounds.
                listing = await call("windows")
                assert listing["frame_seq"] == seq and (listing["width"], listing["height"]) == (1280, 720)
                assert listing["windows"] == [FIRST, SECOND], listing
                assert queries[-1][0] == "native_windows"
                controls = await call("controls", window_id=101)
                assert controls["window"] == FIRST and controls["frame_seq"] == seq
                assert (controls["width"], controls["height"]) == (1280, 720)
                assert controls["table"] and controls["truncated"] is False
                assert [e["n"] for e in controls["elements"]] == [1, 2, 3]
                assert controls["elements"][0]["title"] == "Search"
                assert controls["elements"][1]["enabled"] is False
                assert PASSWORD not in json.dumps(controls, ensure_ascii=False)
                first_table = controls["table"]

                # The same table identifier accompanies the operation; a
                # receipt only means that one synthetic command was sent.
                result = await call("step", lines=["press #1"], expected_table=first_table, after_ms=0)
                assert result["results"] and result["results"][-1].endswith("(ok)"), result
                assert len(sent) == 1 and sent[-1]["element"] == {"table": first_table, "n": 1}
                await call("step", error=True, lines=["press #999"], expected_table=first_table, after_ms=0)
                assert len(sent) == 1
                print("PASS full-screen window inventory, named controls and exactly one indexed press")

                # A repeat lookup creates a new table even for the same
                # window; both the old generation and another window's
                # identical element numbers must be refused.
                current = await call("controls", window_id=101)
                assert current["table"] != first_table
                await call("step", error=True, lines=["press #1"], expected_table=first_table, after_ms=0)
                first_table = current["table"]
                other = await call("controls", window_id=202)
                assert other["window"] == SECOND and other["table"] != first_table
                await call("step", error=True, lines=["press #1"], expected_table=first_table, after_ms=0)
                await call("step", error=True, lines=["press #1"], expected_table="nonexistent", after_ms=0)
                await call("controls", error=True, window_id=999)
                lie_about_window = True
                await call("controls", error=True, window_id=101)
                lie_about_window = False
                assert len(sent) == 1
                print("PASS repeat lookup, changed window and mismatched selected window cannot reuse a number")

                # Simulate a new shared-app session. The synthetic client
                # itself grants only Fixture One and refuses other window ids.
                session.target_app = FIRST["app_id"]
                session.capture_mode = "app"
                session.elements.clear()
                listing = await call("windows")
                assert listing["windows"] == [FIRST], listing
                await call("controls", error=True, window_id=202)
                current = await call("controls", window_id=101)
                assert current["window"] == FIRST
                assert SECOND["title"] not in json.dumps(listing, ensure_ascii=False)
                assert len(sent) == 1
                print("PASS app-only window scope and another app is refused")

                # A synthetic invalid client tries to expose a protected AX
                # role. The service may reject the table, or filter it, but
                # must never return the password to the MCP caller.
                inject_secure = True
                protected = await client.call_tool("ex_c_use_controls", {"window_id": 101})
                assert PASSWORD not in str(protected.content)
                assert PASSWORD not in json.dumps(protected.structuredContent, ensure_ascii=False)
                if not protected.isError:
                    safe = json.loads(protected.content[0].text)
                    assert all(e.get("role") != "AXSecureTextField" for e in safe["elements"])
                inject_secure = False
                print("PASS protected accessibility value is not exposed")

                # Once privacy holds frames, no fresh AX query or indexed
                # action may return the previous visible window contents.
                session.note_frames_held("privacy")
                before_queries = len(queries)
                await call("windows", error=True)
                await call("controls", error=True, window_id=101)
                await call("step", error=True, lines=["press #1"], expected_table=current["table"], after_ms=0)
                assert len(queries) == before_queries and len(sent) == 1
                session.note_frames_held(None)
                push()
                print("PASS privacy hold refuses windows, controls and input")

                # A privacy hold arriving after the query started must win
                # over the reply, so old data cannot leave on a late result.
                pause_query = asyncio.Event()
                query_started.clear()
                pending = asyncio.create_task(client.call_tool("ex_c_use_controls", {"window_id": 101}))
                async with asyncio.timeout(3):
                    await query_started.wait()
                session.note_frames_held("privacy")
                pause_query.set()
                async with asyncio.timeout(3):
                    pending_result = await pending
                assert pending_result.isError, pending_result.content
                assert len(sent) == 1
                session.note_frames_held(None)
                push()
                print("PASS late AX reply cannot cross a privacy hold")

                # Stop invalidates the current table and must also defeat an
                # AX response that was already in flight when Stop arrived.
                stop_table = (await call("controls", window_id=101))["table"]
                pause_query = asyncio.Event()
                query_started.clear()
                pending = asyncio.create_task(client.call_tool("ex_c_use_controls", {"window_id": 101}))
                async with asyncio.timeout(3):
                    await query_started.wait()
                stopped = await call("stop")
                assert stopped["stopped"]
                pause_query.set()
                async with asyncio.timeout(3):
                    pending_result = await pending
                assert pending_result.isError, pending_result.content
                push()
                await call("step", error=True, lines=["press #1"], expected_table=stop_table, after_ms=0)
                assert len(sent) == 1
                print("PASS stop invalidates current table and late AX reply without another input")
        finally:
            await hub.cancel_control()
            hub.sessions.discard(session)
            await session.close()


if __name__ == "__main__":
    asyncio.run(main())
