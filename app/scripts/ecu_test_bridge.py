"""Test helper bridging Python integration tests to the C++20 ecu-mcp and Unix Hub."""
from __future__ import annotations

import asyncio
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
if str(SRC) not in sys.path:
    sys.path.insert(0, str(SRC))

from ex_c_use.control_path import active_socket


def ecu_mcp_binary() -> str:
    """Return the built or installed C++20 ecu-mcp executable path."""
    candidates = (
        ROOT / "cpp/build/ecu-mcp",
        Path("/Applications/Ex C-use.app/Contents/MacOS/ecu-mcp"),
    )
    for path in candidates:
        if path.is_file():
            return str(path)
    raise FileNotFoundError("ecu-mcp binary not found; run cpp/build.sh first")


class Bridge:
    """Minimal async Unix-socket client matching the Hub control wire protocol."""

    def __init__(self, socket_path: str | None = None):
        self._socket_path = socket_path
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

    async def call(self, op: str, **args):
        path = self._socket_path or str(active_socket())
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
            await self.close() if using_cached else writer.close()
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
