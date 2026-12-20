"""原生服务的测试客户端。仅连接本次测试创建的独立套接字。"""
from __future__ import annotations

import asyncio
import contextlib
import json
import os
from pathlib import Path
import re
import select
import socket
import struct
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
HUB = ROOT / "cpp/build/ecu-hub"


def send(ws, kind, **data):
    ws.send(json.dumps({"type": kind, "data": data}))


def receive(ws, kind, timeout=5, *, reject=()):
    until = time.monotonic() + timeout
    while True:
        msg = json.loads(ws.recv(timeout=max(.001, until - time.monotonic())))
        assert msg["type"] not in reject, msg
        if msg["type"] == kind:
            return msg["data"]
        assert msg["type"] != "error", msg


def frame(ws, seq, image=b"SYNTHETIC_IMAGE", width=800, height=600):
    send(ws, "media.frame.meta", seq=seq, width=width, height=height)
    ws.send(struct.pack(">BdI", 1, time.monotonic(), seq) + image)


def test_env(home):
    return dict(HOME=str(home), CFFIXED_USER_HOME=str(home), PATH="/usr/bin:/bin")


@contextlib.contextmanager
def native_hub(binary=HUB, *, provider="archive-external:external", fixture=None):
    """原生进程分配回环端口。测试不复用任何已安装应用的 HOME 或服务。"""
    with tempfile.TemporaryDirectory(prefix="ecu-wire.", dir="/tmp") as tmp:
        home = Path(tmp)
        if fixture is not None:
            cli = home / ".local/bin/claude"
            cli.parent.mkdir(parents=True)
            cli.write_text("#!/bin/sh\ncat <<'ANSWER'\n" + fixture + "\nANSWER\n")
            cli.chmod(0o700)
            provider = "claude-code:fixture"
        args = [str(binary), "serve", "--port", "0", "--app-provider", provider]
        with subprocess.Popen(args, cwd=tmp, env=test_env(home), stdin=subprocess.PIPE,
                              stderr=subprocess.PIPE, stdout=subprocess.DEVNULL) as proc:
            try:
                assert select.select([proc.stderr], [], [], 8)[0], "内置服务启动超时"
                line = proc.stderr.readline().decode()
                match = re.search(r"ws://127\.0\.0\.1:(\d+)/v1/session", line)
                assert match, line
                port = int(match[1])
                sock = home / ".ex-c-use" / f"control-{port}.sock"
                assert sock.is_socket() and str(sock) in line
                yield port, sock
            finally:
                proc.stdin.close()
                try:
                    assert proc.wait(timeout=6) == 0, proc.stderr.read().decode()
                except subprocess.TimeoutExpired:
                    proc.kill()
                    raise


def control(sock, op, **params):
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
        client.settimeout(6)
        client.connect(str(sock))
        client.sendall(json.dumps(dict(op=op, **params)).encode() + b"\n")
        with client.makefile("rb") as f:
            return json.loads(f.readline())


class MCP:
    """支持并行请求和乱序响应，便于验证停止操作无需等待 AX 回复。"""
    def __init__(self, process):
        self.process = process
        self.sequence = 0
        self.received = {}
        self.buffer = b""

    def request(self, method, params=None):
        self.sequence += 1
        msg = dict(jsonrpc="2.0", method=method, params=params or {})
        if not method.startswith("notifications/"):
            msg["id"] = self.sequence
        self.process.stdin.write(json.dumps(msg).encode() + b"\n")
        self.process.stdin.flush()
        return self.sequence

    def start(self, tool, **arguments):
        return self.request("tools/call", dict(name="ex_c_use_" + tool, arguments=arguments))

    def reply(self, seq, timeout=6):
        until = time.monotonic() + timeout
        while seq not in self.received:
            while b"\n" not in self.buffer:
                assert select.select([self.process.stdout], [], [], max(0, until - time.monotonic()))[0], seq
                block = os.read(self.process.stdout.fileno(), 65536)
                assert block, "MCP 意外退出"
                self.buffer += block
            raw, self.buffer = self.buffer.split(b"\n", 1)
            msg = json.loads(raw)
            assert "error" not in msg and msg["id"] not in self.received, msg
            self.received[msg["id"]] = msg["result"]
        return self.received.pop(seq)

    def finish(self, seq, *, failure=False, timeout=6):
        out = self.reply(seq, timeout)
        assert bool(out.get("isError")) == failure, out
        text = out["content"][0]["text"]
        return text if failure else json.loads(text)

    def call(self, tool, *, failure=False, **arguments):
        return self.finish(self.start(tool, **arguments), failure=failure)


@contextlib.contextmanager
def mcp_session(binary=HUB, *, fixture=None, **hello):
    from websockets.sync.client import connect
    with native_hub(binary, fixture=fixture) as (port, sock):
        home = sock.parents[1]
        env = dict(test_env(home), EX_C_USE_PORT=str(port))
        with connect(f"ws://127.0.0.1:{port}/v1/session", proxy=None) as ws:
            send(ws, "session.create", **(dict(mode="background", confirmations=True, capture="screen",
                                               capabilities=["native.accessibility"]) | hello))
            assert receive(ws, "session.created")["brain"].startswith("ex_c_use_cpp/")
            frame(ws, 7)
            assert control(sock, "observe")["value"]["seq"] == 7
            with subprocess.Popen([str(binary.with_name("ecu-mcp")), "--client", "fixture"],
                                  cwd=home, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
                try:
                    gateway = MCP(proc)
                    response = gateway.reply(gateway.request("initialize", dict(
                        protocolVersion="2025-03-26", capabilities={}, clientInfo=dict(name="fixture", version="1"))))
                    assert response["serverInfo"]["name"] == "ex_c_use"
                    gateway.request("notifications/initialized")
                    assert len(gateway.reply(gateway.request("tools/list"))["tools"]) == 14
                    yield ws, gateway
                finally:
                    proc.stdin.close()
                    try:
                        assert proc.wait(timeout=6) == 0
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        raise


class Bridge:
    """Minimal async Unix-socket client matching the Hub control wire protocol."""

    def __init__(self, socket_path: Path):
        self._socket_path = str(socket_path)
        self._reader: asyncio.StreamReader | None = None
        self._writer: asyncio.StreamWriter | None = None
        self._stream_path: str | None = None

    async def close(self) -> None:
        if self._writer is not None:
            self._writer.close()
            try:
                await self._writer.wait_closed()
            except Exception:
                pass
        self._reader = None
        self._writer = None
        self._stream_path = None

    async def ready(self, process, mode="background"):
        async with asyncio.timeout(12):
            while process.poll() is None:
                try:
                    info = await self.call("observe")
                except ValueError:
                    await asyncio.sleep(.05)
                    continue
                if info.get("capture") != "app" or info.get("mode") != mode:
                    raise RuntimeError("测试要求只共享样例应用并使用指定模式。")
                return info
        raise RuntimeError("测试客户端已退出。")

    async def call(self, op: str, **args):
        path = self._socket_path
        continuous = op in ("step", "act", "finish_control")
        using_cached = continuous and self._writer is not None and self._stream_path == path
        if continuous and self._writer is not None and not using_cached:
            await self.close()
        if op == "finish_control" and not using_cached:
            return {"completed": False}
        if using_cached:
            reader, writer = self._reader, self._writer
        else:
            reader, writer = await asyncio.open_unix_connection(path, limit=16 << 20)

        payload = dict(args, op=op)
        if continuous:
            payload["continuous"] = True
        writer.write((json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8"))
        await writer.drain()
        raw = await asyncio.wait_for(reader.readline(), timeout=15)
        if not raw:
            if using_cached:
                await self.close()
            else:
                writer.close()
            raise ValueError("ECU 连接中断。")
        reply = json.loads(raw.decode("utf-8"))
        keep = continuous and bool(reply.get("continuous"))
        if keep:
            self._reader, self._writer, self._stream_path = reader, writer, path
        elif using_cached:
            await self.close()
        else:
            writer.close()
            try:
                await writer.wait_closed()
            except Exception:
                pass
        if "error" in reply:
            raise ValueError(reply["error"])
        if "value" in reply:
            return reply["value"]
        raise ValueError("Ex C-use 未连接。")


@contextlib.asynccontextmanager
async def app_connection():
    with native_hub() as (port, sock):
        bridge = Bridge(sock)
        try:
            yield port, bridge
        finally:
            await bridge.close()
