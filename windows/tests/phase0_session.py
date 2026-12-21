"""第 0 阶段跨进程协议自测。仅启动本目录构建的 Hub/MCP，模拟客户端始终在内存中。"""
import argparse
import base64
import contextlib
import hashlib
import hmac
import json
import os
from pathlib import Path
import queue
import secrets
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

WIN = sys.platform == "win32"
TOOLS = set("observe windows controls step act keys sequence stop tasks task_status run_task set_mode decide point".split())
HEADER = struct.Struct(">BdI")


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def environment(root):
    env = {k: os.environ[k] for k in ("SYSTEMROOT", "WINDIR", "COMSPEC", "SystemDrive") if k in os.environ}
    env["PATH"] = str(Path(env["SYSTEMROOT"]) / "System32") if WIN else "/usr/bin:/bin"
    for key in ("HOME", "CFFIXED_USER_HOME", "USERPROFILE", "APPDATA", "LOCALAPPDATA", "TMP", "TEMP", "TMPDIR"):
        env[key] = str(root)
    return env


def jpeg(bright):
    """构造两张 8×8 灰度 JPEG。单个 DCT 块，仅直流分量不同。"""
    def segment(kind, data):
        return struct.pack(">BBH", 255, kind, len(data) + 2) + data
    table = segment(0xDB, b"\x00" + bytes([32]) * 64)
    image = segment(0xC0, bytes.fromhex("08 0008 0008 01 01 11 00"))
    dc = segment(0xC4, bytes([0, 1, 1]) + bytes(14) + bytes([0, 4]))
    ac = segment(0xC4, bytes([16, 1]) + bytes(15) + b"\x00")
    scan = segment(0xDA, bytes.fromhex("01 01 00 00 3f 00"))
    return b"\xff\xd8" + table + image + dc + ac + scan + bytes([0xA1 if bright else 0x3F]) + b"\xff\xd9"


@contextlib.contextmanager
def process(path, args, home, env):
    require(path.is_file(), "缺少服务二进制")
    proc = subprocess.Popen([str(path), *args], cwd=home, env=env, stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, bufsize=0)
    try:
        yield proc
    finally:
        try:
            proc.stdin.close()
            proc.wait(6)
        except (BrokenPipeError, subprocess.TimeoutExpired):
            proc.kill()
            proc.wait()
            raise RuntimeError("服务收到 EOF 后未正常退出") from None
        finally:
            proc.stdout.close()
        require(proc.returncode == 0, "服务异常退出")


class MCP:
    def __init__(self, proc):
        self.proc = proc
        self.events = queue.Queue()
        self.serial = 0
        self.pending = {}
        def read():
            for line in proc.stdout:
                self.events.put(json.loads(line))
            self.events.put(None)
        threading.Thread(target=read, daemon=True).start()

    def send(self, method, **params):
        self.serial += 1
        data = {"jsonrpc": "2.0", "id": self.serial, "method": method, "params": params}
        self.proc.stdin.write((json.dumps(data) + "\n").encode())
        self.proc.stdin.flush()
        return self.serial

    def tool(self, name, **kwargs):
        return self.send("tools/call", name="ex_c_use_" + name, arguments=kwargs)

    def result(self, mid, timeout=5):
        end = time.monotonic() + timeout
        while mid not in self.pending:
            try:
                value = self.events.get(timeout=max(0, end - time.monotonic()))
            except queue.Empty:
                raise RuntimeError("MCP 响应超时") from None
            require(value and "result" in value, "MCP 响应缺少 result")
            self.pending[value["id"]] = value["result"]
        return self.pending.pop(mid)


def content(result):
    require(not result.get("isError"), "预期成功的工具返回了错误")
    return json.loads(result["content"][0]["text"])


def blocked(result, code=None):
    require(result.get("isError") and all(c["type"] != "image" for c in result["content"]),
            "预期被拦截的请求未安全失败")
    if code:
        require(code in result["content"][0]["text"], "错误码不符合协议")


class Wire:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), 4)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.file = self.sock.makefile("rb")
        key = base64.b64encode(secrets.token_bytes(16)).decode()
        upgrade = (f"GET /v1/session HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n"
                   "Connection: Upgrade\r\nUpgrade: websocket\r\n"
                   f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n")
        self.sock.sendall(upgrade.encode())
        require(self.file.readline(4096).startswith(b"HTTP/1.1 101 "), "WebSocket 升级失败")
        expected = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
        seen = False
        for _ in range(40):
            line = self.file.readline(4096)
            if line == b"\r\n":
                break
            seen |= line.strip() == b"Sec-WebSocket-Accept: " + expected
        require(seen, "WebSocket 握手响应不匹配")

    def close(self):
        self.file.close()
        self.sock.close()

    def send(self, opcode, data):
        mask = secrets.token_bytes(4)
        n = len(data)
        require(n <= 65535, "模拟数据包过长")
        prefix = bytes([128 | opcode, 128 | min(126, n)])
        if n >= 126:
            prefix += struct.pack(">H", n)
        self.sock.sendall(prefix + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def event(self, kind, **data):
        self.send(1, json.dumps({"type": kind, "id": secrets.token_hex(8), "ts": time.monotonic(),
                                "data": data}).encode())

    def receive(self):
        head = self.file.read(2)
        if len(head) != 2:
            raise EOFError
        require(head[0] & 128 and not head[1] & 128, "服务端帧头错误")
        size = head[1] & 127
        if size == 126:
            size, = struct.unpack(">H", self.file.read(2))
        elif size == 127:
            size, = struct.unpack(">Q", self.file.read(8))
        require(size < 1 << 20, "响应帧过大")
        data = self.file.read(size)
        code = head[0] & 15
        if code == 8:
            raise EOFError
        if code == 10:
            return "pong", data
        require(code == 1, "未预期的媒体数据")
        payload = json.loads(data)
        return payload["type"], payload["data"]

    def expect(self, kind):
        for _ in range(64):
            event, data = self.receive()
            if event == kind:
                return data
            require(event not in ("computer.commands", "confirm.request", "ax.query", "video.control.result"),
                    "出现预期之外的控制或确认请求")
        raise RuntimeError("未收到预期事件 " + kind)

    def sync(self):
        token = secrets.token_bytes(8)
        self.send(9, token)
        require(self.expect("pong") == token, "回环屏障失败")

    def frame(self, seq, captured, bright=False, x=0, meta=True):
        if meta:
            self.event("media.frame.meta", seq=seq, width=8, height=8, captured=captured,
                       display={"x": x, "y": 0, "width": 8, "height": 8})
        self.send(2, HEADER.pack(1, captured, seq) + jpeg(bright))

    def create(self, owner, nonce, capture="app"):
        proof = hmac.digest(owner.encode(), b"ex_c_use owner app\n" + nonce.encode(), "sha256").hex()
        self.event("session.create", mode="background", modes=["background", "drive"], capture=capture,
                   platform="windows", target_app="ECU.MemoryFixture", drive_consent=False, confirmations=True,
                   capabilities=["native.accessibility"], owner_nonce=nonce, owner_proof=proof)

    def refused(self):
        try:
            for _ in range(10):
                event, _ = self.receive()
                require(event != "session.created" and event != "computer.commands", "错误会话被授权")
        except (EOFError, ConnectionResetError, ConnectionAbortedError):
            return
        raise RuntimeError("会话未被关闭")


def probe(port, owner, mcp):
    require(HEADER.size == 13, "帧头长度错误")
    init = mcp.result(mcp.send("initialize", protocolVersion="2025-06-18", capabilities={},
                               clientInfo={"name": "ecu-fixture", "version": "1"}))
    require(init["serverInfo"] == {"name": "ex_c_use", "version": "1.3.19-cpp20"}, "MCP 版本不匹配")
    tools = mcp.result(mcp.send("tools/list"))["tools"]
    require(len(tools) == 14 and {t["name"] for t in tools} == {"ex_c_use_" + k for k in TOOLS},
            "MCP 工具清单错误")
    if WIN:
        require("Windows" in init["instructions"], "客户端说明未切换到 Windows")
        with contextlib.closing(Wire(port)) as wrong:
            wrong.create(owner, secrets.token_hex(24), "screen")
            wrong.refused()
    with contextlib.closing(Wire(port)) as wrong:
        wrong.create(secrets.token_hex(32), secrets.token_hex(24))
        wrong.refused()
    with contextlib.closing(Wire(port)) as ws:
        nonce = secrets.token_hex(24)
        ws.create(owner, nonce)
        created = ws.expect("session.created")
        expected = hmac.digest(owner.encode(), b"ex_c_use owner brain\n" + nonce.encode(), "sha256").hex()
        require(hmac.compare_digest(expected, created["owner_proof"]), "Hub 身份校验失败")
        with contextlib.closing(Wire(port)) as replay:
            replay.create(owner, nonce)
            replay.refused()
        ws.frame(1, 1.0)
        ws.sync()
        view = mcp.result(mcp.tool("observe"))
        require(content(view)["seq"] == 1 and content(view)["capture"] == "app" and
                base64.b64decode(view["content"][1]["data"]) == jpeg(False), "首帧错误")
        blocked(mcp.result(mcp.tool("act", mode="drive", lines=["click 2 2"])))
        blocked(mcp.result(mcp.tool("step", expected_seq=99, lines=["click 2 2"])), "stale_frame")
        # 一次合成回执。先插入编号更高但拍摄时间早于动作的旧帧，再发送真正的新帧。
        step = mcp.tool("step", expected_seq=1, lines=["click 2 2"], after_ms=1000)
        command = ws.expect("computer.commands")
        require(command["frame_seq"] == 1 and len(command["cmds"]) == 1, "动作帧绑定错误")
        cmd = command["cmds"][0]
        require(cmd["feedback_frame"] is True, "没有请求动作后画面")
        ws.event("computer.command.results", results=[{"cmd_id": cmd["cmd_id"], "ok": True, "feedback_after": 3.0}])
        ws.frame(2, 2.0, bright=True)
        ws.expect("media.frame.refresh")
        ws.frame(3, 4.0, bright=True)
        feedback = mcp.result(step)
        data = content(feedback)
        require(data["seq"] == 3 and data["executed"] and data["changed"] and data["fresh_frame"] and
                base64.b64decode(feedback["content"][1]["data"]) == jpeg(True), "未核实动作后新帧")
        blocked(mcp.result(mcp.tool("act", expected_seq=1, lines=["click 1 1"])), "stale_frame")
        confirm = mcp.tool("act", expected_seq=3, lines=["press alt+f4"])
        question = ws.expect("confirm.request")
        ws.event("confirm.reply", confirm_id=question["confirm_id"], approved=False)
        require("cancelled" in content(mcp.result(confirm))[0], "取消确认后操作未中止")
        ws.sync()
        mcp.result(mcp.tool("stop", completed=True))
        ws.event("client.state", frames_held="password")
        ws.frame(4, 4.5)
        ws.sync()
        blocked(mcp.result(mcp.tool("observe")))
        blocked(mcp.result(mcp.tool("windows")))
        ws.event("client.state", frames_held=None)
        ws.frame(4, 4.5)
        ws.sync()
        blocked(mcp.result(mcp.tool("observe")))
        ws.frame(5, 5.0, meta=False)
        ws.sync()
        blocked(mcp.result(mcp.tool("observe")))
        ws.event("media.frame.meta", seq=5, width=8, height=8, captured=5.0,
                 display={"x": 0, "y": 0, "width": 8, "height": 8})
        ws.sync()
        require(content(mcp.result(mcp.tool("observe")))["seq"] == 5, "隐私恢复失败")
        # 仅测 Hub 已有控制消息，不发送 WebRTC 视频，不冒充视频链路实测。
        epoch = secrets.token_hex(16)
        ws.event("video.control.begin", session_epoch=epoch)
        require(ws.expect("video.control.result")["status"] == "ready", "控制代次未就绪")
        ws.frame(6, 6.0, x=25)
        ws.event("video.control.action", session_epoch=epoch, id=1, expected_seq=5, lines=["click 2 2"])
        require(ws.expect("video.control.result")["status"] == "stale_frame", "窗口几何变化未拦截")
        ws.event("video.control.action", session_epoch=epoch, id=1, expected_seq=6, lines=["click 2 2"])
        require(ws.expect("video.control.result")["status"] == "duplicate", "重复动作未拦截")
        ws.event("video.control.end", session_epoch=epoch)
        ws.event("video.control.action", session_epoch=epoch, id=2, expected_seq=6, lines=["click 2 2"])
        require(ws.expect("video.control.result")["status"] == "stale_session", "过期代次未拦截")
        ws.frame(7, 7.0, x=25)
        ws.sync()
        if WIN:
            ws.event("video.control.begin", session_epoch=epoch)
            require(ws.expect("video.control.result")["status"] == "unavailable", "已撤销的代次被复用")
            # 一个合法确认在窗口移动之后到达，也必须拒绝旧动作。
            late = mcp.tool("act", expected_seq=7, lines=["press alt+f4"])
            question = ws.expect("confirm.request")
            ws.frame(8, 8.0, x=50)
            ws.event("confirm.reply", confirm_id=question["confirm_id"], approved=True)
            blocked(mcp.result(late), "stale_frame")
            ws.sync()
        query = mcp.tool("windows")
        ws.expect("ax.query")
        # 不回复 ax.query，请求急停必须早于 Hub 的 5 秒查询超时。
        stop = mcp.tool("stop", completed=False)
        require(content(mcp.result(stop, timeout=2))["stopped"], "急停未及时响应")
        blocked(mcp.result(query, timeout=2))
        if WIN:
            blocked(mcp.result(mcp.tool("observe")))
            ws.frame(9, 9.0)
            ws.sync()
            require(content(mcp.result(mcp.tool("observe")))["seq"] == 9, "停止后仍返回旧帧")
            ws.event("computer.input.nack", reason="manual_takeover")
            ws.refused()
            blocked(mcp.result(mcp.tool("observe")))


def run(folder, host_regression=False):
    require(WIN or (host_regression and sys.platform == "darwin"), "此项验收需要 Windows 10/11")
    suffix = ".exe" if WIN else ""
    with tempfile.TemporaryDirectory(prefix="ecu0-", dir=None if WIN else "/tmp") as temp:
        root = Path(temp)
        env = environment(root)
        owner = secrets.token_hex(32)
        marker = root / ("Ex C-use" if WIN else ".ex-c-use") / "app-endpoint"
        ready = root / "ready"
        with process(folder / ("ecu-hub" + suffix), ["serve", "--port", "0", "--ready-file", "ready"],
                     root, dict(env, EX_C_USE_OWNER_TOKEN=owner)) as hub:
            end = time.monotonic() + 8
            while not ready.exists() and hub.poll() is None and time.monotonic() < end:
                time.sleep(0.025)
            require(ready.exists() and marker.is_file(), "Hub 未发布隔离端点")
            port = int(marker.read_text(encoding="ascii").split()[0])
            require(0 < port <= 65535, "分配的测试端口无效")
            with process(folder / ("ecu-mcp" + suffix), ["--client", "ecu-test"], root, env) as mcp:
                probe(port, owner, MCP(mcp))
        require(not marker.exists(), "Hub 未清理控制端点")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--mac-regression", action="store_true", help="仅使用隔离的原生 macOS 构建做协议回归")
    args = parser.parse_args()
    run(args.bin.resolve(), args.mac_regression)
    print(("Windows" if WIN else "macOS") + " 跨进程协议回归通过，仅使用内存合成数据。")
