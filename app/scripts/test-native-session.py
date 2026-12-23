#!/usr/bin/env python3
"""Native hub regression tests using only mock audio, fake planning and loopback sockets."""
from __future__ import annotations

import argparse
import contextlib
import hmac
import io
import json
import os
from pathlib import Path
import re
import secrets
import select
import shutil
import socket
import struct
import subprocess
from tempfile import TemporaryDirectory
import threading
import time
import wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from websockets.sync.client import connect
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ecu_test_bridge import send, receive, control

ROOT = Path(__file__).resolve().parents[2]
TONE = struct.pack("<2h", 640, -640) * 6000


class LocalASR(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        srv = self.server
        body = self.rfile.read(int(self.headers["Content-Length"]))
        srv.calls.append((self.path, self.headers, body))
        srv.called.set()
        if srv.reply == "redirect":
            self.send_response(307)
            self.send_header("Location", f"http://127.0.0.1:{srv.server_port}/redirect-target")
            self.end_headers()
            return
        if srv.reply == "slow":
            srv.release.wait(timeout=5)
        result = json.dumps({"text": srv.reply}).encode()
        with contextlib.suppress(BrokenPipeError, ConnectionResetError):
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(result)))
            self.end_headers()
            self.wfile.write(result)


def record(ws, data, kind=2):
    for seq, start in enumerate(range(0, len(data), 9600)):
        ws.send(struct.pack(">BdI", kind, time.monotonic(), seq) + data[start:start+9600])
    send(ws, "input.audio.end")


@contextlib.contextmanager
def hub_session(binary, spec="", *, base_url="", models=None, language="ZH-CN", silent_planner=False,
                hello=None, automatic=False, planner_url="", owner=False):
    with TemporaryDirectory(prefix="ecu-audio-", dir="/tmp") as tmp:
        sock = f"{tmp}/c.sock"
        if hello is not None:
            (Path(tmp) / ".ex-c-use").mkdir(mode=0o700)
            sock = f"{tmp}/.ex-c-use/control-18765.sock"
        env = dict(HOME=tmp, PATH="/usr/bin:/bin", EX_C_USE_MODELS_DIR=str(models or tmp))
        create = dict(hello or dict(mode="dry-run", confirmations=True))
        if owner:
            key = secrets.token_hex(32)
            nonce = secrets.token_hex(16)
            env["EX_C_USE_OWNER_TOKEN"] = key
            create.update(owner_nonce=nonce,
                          owner_proof=hmac.digest(key.encode(), ("ex_c_use owner app\n" + nonce).encode(), "sha256").hex())
        if base_url:
            env["EX_C_USE_WHISPER_LOCAL_BASE_URL"] = base_url
        args = [str(binary), "serve", "--port", "0", "--socket", sock, "--app-provider", "fake:demo"]
        if planner_url:
            assert planner_url.startswith("http://127.0.0.1:")
            env.update(OPENAI_API_KEY="test-only", OPENAI_BASE_URL=planner_url)
            args[-1] = "openai:loopback"
        if silent_planner:
            stub = Path(tmp) / ".local/bin/claude"
            stub.parent.mkdir(parents=True)
            stub.write_text("#!/bin/sh\ntrap '' TERM\nprintf '%s' $$ > started\nexec /bin/sleep 10\n")
            stub.chmod(0o700)
            args[-1] = "claude-code:test"
        if spec:
            args += ["--stt", spec, "--stt-language", language]
        with subprocess.Popen(args, stdin=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=tmp) as proc:
            try:
                line = proc.stderr.readline().decode()
                url = re.search(r"ws://127\.0\.0\.1:\d+/v1/session", line)
                assert url, line
                with connect(url[0], proxy=None) as ws:
                    send(ws, "session.create", **create)
                    created = receive(ws, "session.created")
                    assert created.get("automatic_input", False) is automatic, created
                    assert bool(created.get("owner_proof")) is owner, created
                    assert created["brain"].startswith("ex_c_use_cpp/") and created["voice_local"]
                    assert created.get("stt", "") == spec
                    send(ws, "media.frame.meta", seq=7, width=800, height=600)
                    ws.send(struct.pack(">BdI", 1, time.monotonic(), 7) + b"SYNTHETIC_IMAGE")
                    yield ws, sock
            finally:
                proc.stdin.close()
                try:
                    assert proc.wait(timeout=10) == 0, proc.stderr.read().decode()
                except subprocess.TimeoutExpired:
                    proc.kill()
                    raise


def verify_task(ws, title):
    active = receive(ws, "task.updated", 35)
    assert active["origin"] == "user" and active["title"] == title and active["state"] == "active", active
    done = active
    while done["state"] == "active":
        done = receive(ws, "task.updated")
    assert done["state"] == "done" and done["task_id"] == active["task_id"], done
    label = receive(ws, "computer.label.updated")
    assert label == {"label": "Listening", "control_active": False}


def loopback_cases(binary):
    with ThreadingHTTPServer(("127.0.0.1", 0), LocalASR) as server:
        server.calls, server.called, server.release = [], threading.Event(), threading.Event()
        runner = threading.Thread(target=server.serve_forever, daemon=True)
        runner.start()
        base = f"http://127.0.0.1:{server.server_port}/v1"
        try:
            with hub_session(binary, "whisper-local:test-model", base_url=base) as (ws, _):
                send(ws, "live.start", provider="fake:demo")
                assert receive(ws, "live.state")["on"] is False
                for silence in [b"", bytes(48000), bytes(24000 * 2 * 120 + 2)]:
                    record(ws, silence)
                    err = receive(ws, "error")
                    assert err["code"] == "audio" and not err.get("speech_fallback")
                assert not server.calls
                server.reply = "[music]   请打开窗口。"
                record(ws, TONE)
                verify_task(ws, "请打开窗口。")
                path, headers, body = server.calls[0]
                assert path == "/v1/audio/transcriptions" and not headers.get("Authorization")
                assert b'\r\n\r\ntest-model\r\n' in body and b'\r\n\r\nzh\r\n' in body
                with wave.open(io.BytesIO(body[body.index(b"RIFF"):])) as wav:
                    assert (wav.getnchannels(), wav.getframerate(), wav.getsampwidth()) == (1, 16000, 2)
                    assert wav.getnframes() == len(TONE) // 3
                server.reply = "停止！"
                record(ws, TONE)
                assert receive(ws, "computer.label.updated", reject=("task.updated",))["label"] == "Paused"
                server.reply = "redirect"
                record(ws, TONE)
                error = receive(ws, "error", reject=("task.updated",))
                assert error["speech_fallback"] and "重定向" in error["message"]
                assert len(server.calls) == 3
                server.reply = "slow"
                server.called.clear()
                record(ws, TONE)
                assert server.called.wait(timeout=3)
                record(ws, TONE)
                assert receive(ws, "error")["code"] == "audio_busy"
                send(ws, "computer.input.nack", scope="escape", cmd_ids=[], released=[])
                assert receive(ws, "computer.label.updated", 1, reject=("task.updated",))["label"] == "Paused"
                server.release.set()
                time.sleep(.15)
                send(ws, "input.text.append", text="stop the timer", spoken=True)
                verify_task(ws, "stop the timer")
                assert len(server.calls) == 4
            with hub_session(binary, "whisper-local", base_url="http://192.0.2.1:8178/v1") as (ws, _):
                record(ws, TONE)
                assert receive(ws, "error", 2)["speech_fallback"]
        finally:
            server.release.set()
            server.shutdown()
            runner.join()


def control_cases(binary):
    with hub_session(binary) as (ws, sock):
        send(ws, "live.start", provider="fake:demo")
        assert receive(ws, "live.state")["audio_kind"] == 4
        send(ws, "live.stop")
        assert not receive(ws, "live.state")["on"]
        record(ws, TONE, kind=4)
        assert "没有收到录音" in receive(ws, "error")["message"]
        record(ws, TONE)
        assert receive(ws, "error")["speech_fallback"]
        send(ws, "input.text.append", text="(music) stop!", spoken=True)
        assert receive(ws, "computer.label.updated", reject=("task.updated",))["label"] == "Paused"
        for continuous in (False, True):
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                client.connect(sock)
                client.settimeout(5)
                req = dict(op="act", lines=["move 40 60"], continuous=continuous, after_ms=0)
                client.sendall(json.dumps(req).encode() + b"\n")
                data = receive(ws, "computer.commands")
                assert data["control_active"] == continuous
                send(ws, "computer.command.results", results=[dict(cmd_id=data["cmds"][0]["cmd_id"], ok=True)])
                assert "value" in json.loads(client.recv(4096))
            if continuous:
                label = receive(ws, "computer.label.updated", 2)
                assert label["label"] == "Listening" and not label["control_active"]


AUTO = dict(mode="background", modes=["dry-run", "background", "drive"], drive_consent=True,
            capabilities=["input.auto"], confirmations=True, capture="screen")


def automatic_access_cases(binary):
    for overrides in (dict(mode="dry-run"), dict(mode="guide"), dict(capabilities=[]),
                      dict(modes=["background"]), dict(drive_consent=False)):
        with hub_session(binary, hello=dict(AUTO, **overrides)) as (ws, sock):
            for op, extra in (("step", dict(lines=["move 1 2"])), ("set_mode", {}),
                              ("run_task", dict(text="test", provider="fake:demo"))):
                assert "error" in control(sock, op, mode="drive", **extra)
            assert "error" in control(sock, "run_task", text="test", mode="auto")
            assert not control(sock, "observe")["value"].get("automatic_input")
            assert ws.ping().wait(2)

    with hub_session(binary, hello=AUTO, automatic=True) as (ws, sock):
        for mode in ("auto", "guide", None, True, 42, ""):
            assert "error" in control(sock, "step", lines=["move 1 2"], mode=mode)
        assert "error" in control(sock, "set_mode", mode="drive")  # one-shot connection
        assert "error" in control(sock, "step", lines=["move 1 2"], mode="drive", expected_seq=6)
        send(ws, "client.state", frames_held="frame held: focused password field has no bounds")
        assert ws.ping().wait(2)
        assert "error" in control(sock, "act", lines=["move 1 2"], mode="drive")
        send(ws, "client.state", held=[], pointer=dict(x=0, y=0), drive_consent=True)
        assert ws.ping().wait(2)
        assert "error" in control(sock, "step", lines=["move 1 2"], mode="background")
        send(ws, "media.frame.meta", seq=8, width=800, height=600)
        ws.send(struct.pack(">BdI", 1, time.monotonic(), 8) + b"NEW_FRAME")
        assert ws.ping().wait(2)
        assert control(sock, "observe")["value"]["automatic_input"]
        # Changing permission during an in-flight confirmation invalidates it.
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as c:
            c.settimeout(4)
            c.connect(sock)
            c.sendall(b'{"op":"act","lines":["press cmd+q"],"mode":"drive"}\n')
            req = receive(ws, "confirm.request", reject=("computer.commands",))
            assert req["summary"].startswith("前台 · ")
            send(ws, "client.state", drive_consent=False)
            send(ws, "confirm.reply", confirm_id=req["confirm_id"], approved=True)
            assert "error" in json.loads(c.recv(4096))
        send(ws, "client.state", drive_consent=True)
        assert ws.ping().wait(2)
        assert "error" in control(sock, "step", lines=["move 1 2"], mode="drive")
        assert not control(sock, "observe")["value"].get("automatic_input")
        assert "value" in control(sock, "stop")
        assert receive(ws, "computer.label.updated", reject=("computer.commands",))["label"] == "Paused"


def automatic_feedback_cases(binary):
    # A transient image can finish encoding after the action, even though
    # its pixels predate the mouse-up. Neither wire order makes it fresh.
    with hub_session(binary, hello=AUTO, automatic=True) as (ws, sock):
        def step(seq, captured, *, latest=False, meta_first=False):
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as c:
                c.connect(sock)
                c.settimeout(4)
                c.sendall(b'{"op":"step","mode":"drive","lines":["move 10 20"],"after_ms":250}\n')
                cmd = receive(ws, "computer.commands")["cmds"][0]
                assert cmd["feedback_frame"] and cmd["mode"] == "drive"
                send(ws, "computer.command.results", results=[
                    dict(cmd_id=cmd["cmd_id"], ok=True, feedback_after=seq + .5)])

                def picture(n, stamp):
                    def meta():
                        send(ws, "media.frame.meta", seq=n, width=800, height=600, captured=stamp)
                    if meta_first:
                        meta()
                    ws.send(struct.pack(">BdI", 1, n + .9, n) + f"FRAME{n}".encode())
                    if not meta_first:
                        meta()

                picture(seq, captured)
                if latest:
                    assert ws.ping().wait(2)
                    picture(seq + 1, seq + 1.1)
                with c.makefile("rb") as f:
                    return json.loads(f.readline())["value"]

        stale = step(8, 8.1)
        assert stale["executed"] and not stale["fresh_frame"] and "jpeg" not in stale, stale
        fresh = step(9, 9.1, latest=True, meta_first=True)
        assert fresh["seq"] == 10 and fresh["fresh_frame"] and fresh["changed"], fresh
        exact = step(11, 11.5)
        assert exact["fresh_frame"] and exact["seq"] == 11, exact


def automatic_mcp_cases(binary):
    with hub_session(binary, hello=dict(AUTO, capture="app", target_app="Test"), automatic=True) as (ws, sock):
        tmp = str(Path(sock).parents[1])
        env = dict(HOME=tmp, PATH="/usr/bin:/bin")
        with subprocess.Popen([binary.with_name("ecu-mcp"), "--client", "fixture"], env=env, cwd=tmp,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
            def call(name, *, expect=None, held=(), fail=False, **params):
                request = dict(jsonrpc="2.0", id=1, method="tools/call",
                               params=dict(name="ex_c_use_" + name, arguments=params))
                proc.stdin.write(json.dumps(request).encode() + b"\n")
                proc.stdin.flush()
                if expect:
                    batch = receive(ws, "computer.commands", 5)
                    assert batch["control_active"] and batch["cmds"], batch
                    assert all(cmd["mode"] == expect for cmd in batch["cmds"]), batch
                    if name == "sequence":
                        assert all("cue" in cmd for cmd in batch["cmds"]), batch
                    send(ws, "computer.command.results", results=[
                        dict(cmd_id=cmd["cmd_id"], ok=True, observed=dict(held=list(held)))
                        for cmd in batch["cmds"]])
                assert select.select([proc.stdout], [], [], 5)[0], name
                result = json.loads(proc.stdout.readline())["result"]
                assert result.get("isError", False) is fail, result
                content = result["content"][0]["text"]
                return content if fail else json.loads(content)

            try:
                info = call("observe")
                assert info["automatic_input"] and info["can_drive"] and info["capture"] == "app"
                assert info["mode"] == "background"
                step = call("step", mode="drive", lines=["move 5 6"], after_ms=0, expect="drive")
                assert step["mode"] == step["last_input"] == "drive" and step["executed"]
                assert call("observe")["last_input"] == "drive"
                call("act", lines=["move 7 8"], expect="background")
                call("keys", keys=["w"], mode="drive", expect="drive")
                call("sequence", mode="background", actions=[dict(frame=0, line="move 9 10")], expect="background")
                call("act", mode="drive", lines=["hold w"], expect="drive", held=["w"])
                assert "松开" in call("act", mode="background", lines=["move 1 1"], fail=True)
                call("act", mode="drive", lines=["release w"], expect="drive")
                assert call("set_mode", mode="drive")["mode"] == "drive"
                call("act", lines=["move 11 12"], expect="drive")
                # A different control client must not inherit this foreground preference.
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as other:
                    other.connect(sock)
                    other.settimeout(3)
                    other.sendall(b'{"op":"act","lines":["move 11 20"]}\n')
                    cmd = receive(ws, "computer.commands")["cmds"][0]
                    assert cmd["mode"] == "background", cmd
                    send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
                    assert "value" in json.loads(other.recv(4096))
                call("keys", keys=["w"], expect="drive")
                assert call("stop", completed=True)["completed"]
                assert receive(ws, "computer.label.updated")["label"] == "Listening"
                call("act", lines=["move 1 2"], expect="background")
                call("stop")
                assert receive(ws, "computer.label.updated")["label"] == "Paused"
            finally:
                proc.stdin.close()
                assert proc.wait(timeout=4) == 0


def automatic_planner_cases(binary):
    first_action_received = threading.Event()

    class LocalPlanner(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            assert self.path == "/v1/chat/completions"
            prompts.append(json.loads(self.rfile.read(int(self.headers["content-length"]))))
            # Two SSE events, including a split mode prefix and trailing lines.
            answer = answers.pop(0) if answers else 'note "不应到达额外轮次"\n'
            wait_for_first = answer.startswith("move 17 19\n")
            split = len("move 17 19\n") if wait_for_first else 3
            chunks = [b"data: " + json.dumps(dict(choices=[dict(delta=dict(content=text))])).encode()
                      + b"\n\n" for text in (answer[:split], answer[split:])]
            chunks.append(b"data: [DONE]\n\n")
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(sum(map(len, chunks))))
            self.end_headers()
            self.wfile.write(chunks[0])
            self.wfile.flush()
            if wait_for_first:
                assert first_action_received.wait(3), "模型尚未发送剩余内容，WPin 应先执行完整指令"
            self.wfile.write(b"".join(chunks[1:]))

    prompts = []
    answers = []
    with ThreadingHTTPServer(("127.0.0.1", 0), LocalPlanner) as server:
        url = f"http://127.0.0.1:{server.server_port}/v1"
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with hub_session(binary, hello=AUTO, automatic=True, planner_url=url) as (ws, sock):
                def action(mode, line, seq, *, ok=True, refused=False):
                    cmd = receive(ws, "computer.commands", 5)["cmds"][0]
                    assert cmd["mode"] == mode and cmd["line"] == line, cmd
                    result = dict(cmd_id=cmd["cmd_id"], ok=ok, observed=dict(held=[], route_refused=refused))
                    if not ok:
                        result.update(error="bad_command" if refused else "unknown")
                    send(ws, "computer.command.results", results=[result])
                    if ok:
                        send(ws, "media.frame.meta", seq=seq, width=800, height=600)
                        ws.send(struct.pack(">BdI", 1, time.monotonic(), seq) + f"FRAME{seq}".encode())

                def finish(state):
                    while True:
                        task = receive(ws, "task.updated", 5, reject=("computer.commands",))
                        if task["state"] != "active":
                            break
                    assert task["state"] == state, task
                    label = receive(ws, "computer.label.updated", reject=("computer.commands",))
                    assert label["label"] == ("Paused" if state == "stopped" else "Listening"), label
                    return task

                answers[:] = ['background move 10 20\ndrive press cmd+space\n',
                              'drive type "background drive"\nmove 30 40\n', 'done "已切换"\n']
                send(ws, "input.text.append", text="演练两种输入模式")
                action("background", "move 10 20", 8)
                action("drive", "press cmd+space", 9)
                action("drive", 'type "background drive"', 10)
                action("background", "move 30 40", 11)
                assert finish("done")["notes"] == ["已切换"]
                assert len(prompts) == 3
                assert "drive press" in prompts[0]["messages"][0]["content"]
                history = json.dumps(prompts[1], ensure_ascii=False)
                assert "前台" in history and "画面已变化" in history
                assert control(sock, "observe")["value"]["last_input"] == "background"

                answers[:] = ['observe\nmove 99 99\ndone "不应执行"\n', 'done "已重新观察"\n']
                count = len(prompts)
                send(ws, "input.text.append", text="下一轮再看")
                assert finish("done")["notes"] == ["已重新观察"]
                assert len(prompts) == count + 2
                history = json.dumps(prompts[-1], ensure_ascii=False)
                assert "重新查看最新共享画面" in history and "99 99" not in history

                # Only a definitive non-delivery is reconsidered by the model.
                # The pending move and done in the very same SSE chunk are discarded.
                answers[:] = ['press cmd+space\ndrive move 99 99\ndone "错误"\n',
                              'drive press cmd+space\n', 'done "已核对"\n']
                send(ws, "input.text.append", text="检查拒绝后的下一轮")
                action("background", "press cmd+space", 12, ok=False, refused=True)
                action("drive", "press cmd+space", 13)
                assert finish("done")["notes"] == ["已核对"]
                history = json.dumps(prompts[-2], ensure_ascii=False)
                assert "确认没有发送" in history and "99 99" not in history
                assert control(sock, "observe")["value"]["last_input"] == "background"

                count = len(prompts)
                answers[:] = ['drive move 10 10\nbackground move 10 10\ndone "错误"\n']
                send(ws, "input.text.append", text="未知执行结果")
                action("drive", "move 10 10", 14, ok=False)
                finish("stopped")
                assert len(prompts) == count + 1
                # An old JPEG cannot start another inference, even if its
                # sequence number and encoding time follow the command.
                answers[:] = ['drive move 5 8\n', 'done "应丢弃"\n']
                count = len(prompts)
                send(ws, "input.text.append", text="检查反馈画面时间")
                cmd = receive(ws, "computer.commands", 5)["cmds"][0]
                send(ws, "computer.command.results", results=[
                    dict(cmd_id=cmd["cmd_id"], ok=True, feedback_after=20.5)])
                ws.send(struct.pack(">BdI", 1, 22.0, 14) + b"TOO_EARLY")
                send(ws, "media.frame.meta", seq=14, width=800, height=600, captured=20.1)
                failed = finish("failed")
                assert len(prompts) == count + 1 and "新画面" in failed["notes"][0], failed

                answers[:] = ['move 1 2\ndone "仅模拟"\n']
                assert "value" in control(sock, "run_task", text="只模拟", mode="dry-run")
                action("dry-run", "move 1 2", 15)
                finish("done")
                assert "drive press" not in prompts[-1]["messages"][0]["content"]

                answers[:] = ['move 17 19\ndone "提前完成"\n', 'done "流式首动作"\n']
                send(ws, "input.text.append", text="模型仍在输出时发起第一步")
                action("background", "move 17 19", 16)
                first_action_received.set()
                assert finish("done")["notes"] == ["流式首动作"]
        finally:
            server.shutdown()
            thread.join(3)


def video_control_cases(binary):
    hello = dict(mode="background", capture="app", target_app="FixtureApp", confirmations=False)
    reason = "frame held: the focused field in a web page could not be checked"

    def event(ws, operation, epoch="one", **fields):
        send(ws, f"video.control.{operation}", session_epoch=epoch, **fields)

    def action(ws, id_, *, epoch="one", seq=7, lines=("move 10 20",), timeline=None):
        params = dict(id=id_, expected_seq=seq, lines=list(lines))
        if timeline is not None:
            params["timeline"] = timeline
        event(ws, "action", epoch, **params)

    def result(ws, id_, status):
        data = receive(ws, "video.control.result", 3, reject=("computer.commands",))
        assert data["id"] == id_ and data["status"] == status, data
        assert data["ok"] == (status in ("ready", "executed")), data

    for scope, owner in ((hello, False), (dict(hello, capture="screen"), True)):
        with hub_session(binary, hello=scope, owner=owner) as (ws, _):
            event(ws, "begin")
            action(ws, 1)
            assert ws.ping().wait(2)
            with contextlib.suppress(TimeoutError):
                receive(ws, "video.control.result", .2, reject=("computer.commands",))
                raise AssertionError("unauthorized control stream answered")

    with hub_session(binary, hello=hello, owner=True) as (ws, _):
        assert ws.ping().wait(2)
        event(ws, "begin")
        result(ws, 0, "ready")
        action(ws, 1, seq=6)
        result(ws, 1, "stale_frame")
        action(ws, 1)
        result(ws, 1, "duplicate")
        action(ws, 2, lines=("move 1 2", "move 2 3"), timeline=[0, 61])
        result(ws, 2, "invalid_schedule")
        action(ws, 3, lines=("move 1 2", "drag 1 2 3 4"), timeline=[0, 2])
        packet = receive(ws, "computer.commands")
        assert len(packet["cmds"]) == 2, packet
        first, second = packet["cmds"]
        assert all(cmd["mode"] == "background" and cmd["video_epoch"] == "one" and cmd["drag_hz"] == 60
                   for cmd in packet["cmds"]), packet
        assert first["cue"]["id"] == second["cue"]["id"]
        assert second["cue"]["offset_us"] == 33333
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True) for cmd in packet["cmds"]])
        result(ws, 3, "executed")

        action(ws, 4, lines=("press cmd+return",))
        confirmation = receive(ws, "confirm.request", 3, reject=("computer.commands",))
        event(ws, "end")
        send(ws, "confirm.reply", confirm_id=confirmation["confirm_id"], approved=True)
        assert receive(ws, "computer.label.updated", 3, reject=("computer.commands",))["label"] == "Paused"
        action(ws, 5)
        result(ws, 5, "stale_session")

        event(ws, "begin", "two")
        result(ws, 0, "ready")
        send(ws, "client.state", held=[], pointer=dict(x=0, y=0), drive_consent=False,
             frames_held=reason, frames_held_since=1.0)
        assert ws.ping().wait(2)
        action(ws, 1, epoch="two")
        result(ws, 1, "stale_session")
        send(ws, "client.state", held=[], pointer=dict(x=0, y=0), drive_consent=False)
        ws.send(struct.pack(">BdI", 1, time.monotonic(), 8) + b"AFTER_PRIVACY")
        send(ws, "media.frame.meta", seq=8, width=800, height=600)
        assert ws.ping().wait(2)
        action(ws, 2, epoch="two", seq=8)
        result(ws, 2, "stale_session")
        event(ws, "begin", "three")
        result(ws, 0, "ready")
        # A subsequent same-geometry frame (seq 9) keeps seq 8 valid for slow vision models,
        # whereas changing dimensions/display (seq 10) invalidates earlier frames immediately.
        ws.send(struct.pack(">BdI", 1, time.monotonic(), 9) + b"HEARTBEAT_SAME_GEOM")
        send(ws, "media.frame.meta", seq=9, width=800, height=600)
        assert ws.ping().wait(2)
        action(ws, 1, epoch="three", seq=8, lines=("click 40 50",))
        packet = receive(ws, "computer.commands")
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True) for cmd in packet["cmds"]])
        result(ws, 1, "executed")

        ws.send(struct.pack(">BdI", 1, time.monotonic(), 10) + b"RESIZED_WINDOW")
        send(ws, "media.frame.meta", seq=10, width=920, height=600)
        assert ws.ping().wait(2)
        action(ws, 2, epoch="three", seq=8, lines=("click 40 50",))
        result(ws, 2, "stale_frame")
        action(ws, 3, epoch="three", seq=10, lines=("click 40 50",))
        packet = receive(ws, "computer.commands")
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True) for cmd in packet["cmds"]])
        result(ws, 3, "executed")


def privacy_cases(binary):
    reason = "frame held: the focused field in a web page could not be checked"
    clean = dict(held=[], pointer=dict(x=50, y=60), drive_consent=False)

    def sync(ws):
        assert ws.ping().wait(2)

    def hold(ws):
        send(ws, "client.state", **clean, frames_held=reason, frames_held_since=1.0)
        sync(ws)

    def picture(ws, seq):
        ws.send(struct.pack(">BdI", 1, time.monotonic(), seq) + b"NEW_SYNTHETIC_IMAGE")
        send(ws, "media.frame.meta", seq=seq, width=800, height=600)
        sync(ws)

    with hub_session(binary) as (ws, sock):
        hold(ws)
        error = control(sock, "observe")["error"]
        assert "普通文本框" in error and "frame held" not in error, error
        send(ws, "input.text.append", text="等待网页恢复")
        active = receive(ws, "task.updated")
        assert active["state"] == "active"
        # Incomplete or malformed client.state must never lift the hold.
        for bad in [dict(held=[]), dict(pointer={}), dict(**clean, frames_held_since=1),
                    dict(held=[], pointer=dict(x=2)), dict(**clean, frames_held=False)]:
            send(ws, "client.state", **bad)
            sync(ws)
            assert "error" in control(sock, "observe")
        hold(ws)
        picture(ws, 8)
        send(ws, "client.state", **clean)  # the actual Swift nil representation
        send(ws, "client.state", **clean)
        picture(ws, 8)  # a repeated frame from the wrong side of the boundary
        assert "正在等待" in control(sock, "observe")["error"]
        assert "error" in control(sock, "step", lines=["move 10 10"], after_ms=0)
        assert "error" in control(sock, "native_windows")
        send(ws, "live.start", provider="fake:demo")
        assert not receive(ws, "live.state", 2, reject=("computer.commands",))["on"]
        assert control(sock, "tasks")["value"][-1]["state"] == "active"
        picture(ws, 9)
        assert control(sock, "observe")["value"]["seq"] == 9
        task = active
        while task["state"] == "active":
            task = receive(ws, "task.updated", 3, reject=("computer.commands",))
        assert task["state"] == "done" and task["task_id"] == active["task_id"], task
        send(ws, "live.start", provider="fake:demo")
        assert receive(ws, "live.state")["on"]
        send(ws, "live.stop")
        assert not receive(ws, "live.state")["on"]
        # Recovery cannot carry over to the next hold. A stop must wake the task.
        hold(ws)
        send(ws, "input.text.append", text="停止等待")
        assert receive(ws, "task.updated")["state"] == "active"
        send(ws, "computer.input.nack", scope="escape", cmd_ids=[], released=[])
        paused = receive(ws, "computer.label.updated", 1, reject=("computer.commands",))
        assert paused["label"] == "Paused"
        send(ws, "client.state", **clean)
        picture(ws, 10)
        assert control(sock, "tasks")["value"][-1]["state"] == "stopped"

    # The task's own budget takes precedence over the privacy recovery wait.
    with hub_session(binary) as (ws, sock):
        hold(ws)
        start = time.monotonic()
        ticket = control(sock, "run_task", text="等待超时", max_seconds=1)["value"]
        task = receive(ws, "task.updated", 2, reject=("computer.commands",))
        assert task["task_id"] == ticket["task_id"] and task["state"] == "active", task
        task = receive(ws, "task.updated", 3, reject=("computer.commands",))
        assert .9 <= time.monotonic() - start < 3
        assert task["task_id"] == ticket["task_id"] and task["state"] == "failed", task
        assert "超时" in task["notes"][-1] and "error" in control(sock, "observe"), task
        send(ws, "client.state", **clean)
        picture(ws, 8)
        assert control(sock, "task_status", id=ticket["id"])["value"]["state"] == "failed"

    # Hold, recover and change the page before an old planner produces a
    # click. The old line and the late "done" must be discarded together.
    with hub_session(binary, silent_planner=True) as (ws, sock):
        home = Path(sock).parent
        stub = home / ".local/bin/claude"
        stub.write_text("""#!/bin/sh
if [ ! -e started ]; then
    touch started
    for i in $(seq 1 120); do [ ! -e release ] || break; sleep .025; done
    echo 'click 100 100'
    echo 'done "旧画面"'
else
    echo 'done "新画面"'
fi
""")
        send(ws, "input.text.append", text="核对新画面")
        deadline = time.monotonic() + 3
        while not (home / "started").exists():
            assert time.monotonic() < deadline
            time.sleep(.01)
        hold(ws)
        send(ws, "client.state", **clean)
        picture(ws, 8)
        (home / "release").touch()
        while True:
            task = receive(ws, "task.updated", 4, reject=("computer.commands",))
            if task["state"] != "active":
                break
        assert task["state"] == "done" and task["notes"] == ["新画面"], task
        detail = control(sock, "task_status", id=int(task["task_id"]))["value"]
        assert detail["turns"] == 2, detail

    # No blind retries when the app received a command but was interrupted
    # before the acknowledgement reached the gateway.
    for interruption in ["privacy", "user-input"]:
        with hub_session(binary) as (ws, sock), socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
            client.settimeout(2)
            client.connect(sock)
            client.sendall(b'{"op":"step","lines":["move 40 60"],"after_ms":300}\n')
            cmd = receive(ws, "computer.commands")["cmds"][0]["cmd_id"]
            if interruption == "privacy":
                hold(ws)
            else:
                send(ws, "computer.input.nack", scope="user-input", cmd_ids=[cmd], released=[])
            send(ws, "computer.command.results", results=[dict(cmd_id=cmd, ok=True)])
            reply = json.loads(client.makefile("rb").readline())["value"]
            assert not reply["fresh_frame"] and "cancelled" in reply["results"][0], reply
            assert "请先核对结果" in reply["results"][0] and "timeout" not in reply["results"][0]


def cancel_planner(binary):
    with hub_session(binary, silent_planner=True) as (ws, sock):
        send(ws, "input.text.append", text="test")
        assert receive(ws, "task.updated")["state"] == "active"
        started = Path(sock).with_name("started")
        deadline = time.monotonic() + 3
        while not started.exists() and time.monotonic() < deadline:
            time.sleep(.02)
        pid = int(started.read_text())
        send(ws, "computer.input.nack", scope="escape", cmd_ids=[], released=[])
        assert receive(ws, "computer.label.updated", 1)["label"] == "Paused"
        deadline = time.monotonic() + 2
        while True:
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                break
            assert time.monotonic() < deadline, "停止后规划器仍在运行"
            time.sleep(.025)


def mcp_presence(binary):
    with TemporaryDirectory(prefix="ecu-client-", dir="/tmp") as tmp:
        root = Path(tmp)
        env = dict(HOME=tmp, PATH="/usr/bin:/bin")
        # A profile alone no longer implies an installed adapter. Supply a
        # synthetic app record so this test is independent of installed apps.
        bundle = root / "Applications/Codex.app/Contents"
        bundle.mkdir(parents=True)
        (bundle / "Info.plist").write_text("<plist><dict/></plist>")
        shutil.copytree(ROOT / "app/Resources/Skills/ex-c-use", root / ".codex/skills/ex-c-use")
        config = root / ".codex/config.toml"
        fixture = ('[mcp_servers.ex_c_use]\ncommand = "/Applications/Wingpin.app/Contents/MacOS/ecu-mcp"\n'
                   'args = ["--client", "codex"]\nstartup_timeout_sec = 25\n')
        config.write_text(fixture)

        def state():
            rows = subprocess.check_output([binary.with_name("ecu-connect"), "--inventory"],
                                           env=env, cwd=tmp, timeout=5)
            return next(row["state"] for row in json.loads(rows) if row["id"] == "codex")

        assert state() == "configured"
        impostor = root / f".ex-c-use/clients/codex.{os.getpid()}.ready"
        impostor.parent.mkdir(parents=True, exist_ok=True)
        impostor.touch(mode=0o600)
        assert state() == "configured"
        with subprocess.Popen([binary.with_name("ecu-mcp"), "--client", "codex"], env=env, cwd=tmp,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
            def call(i, method):
                msg = dict(jsonrpc="2.0", method=method, id=i, params={})
                proc.stdin.write(json.dumps(msg).encode() + b"\n")
                proc.stdin.flush()
                # Allow the macOS first launch check on a newly built binary.
                timeout = 10 if method == "initialize" else 3
                assert select.select([proc.stdout], [], [], timeout)[0], (method, proc.poll())
                return json.loads(proc.stdout.readline())["result"]

            marker = root / f".ex-c-use/clients/codex.{proc.pid}.ready"
            try:
                assert not marker.exists()
                assert call(1, "initialize")["serverInfo"] == {"name": "ex_c_use", "version": "1.3.22-cpp20"}
                tools = call(2, "tools/list")["tools"]
                assert len({tool["name"] for tool in tools if tool["name"].startswith("ex_c_use_")}) == 14
                by_name = {tool["name"]: tool["inputSchema"] for tool in tools}
                for suffix in ("step", "keys", "act", "sequence", "point"):
                    schema = by_name["ex_c_use_" + suffix]
                    assert schema["properties"]["mode"]["enum"] == ["background", "drive"]
                    assert "mode" not in schema["required"]
                assert marker.read_bytes() == b"" and state() == "loaded"
            finally:
                proc.stdin.close()
                assert proc.wait(timeout=3) == 0
        assert not marker.exists() and state() == "configured" and config.read_text() == fixture


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--hub", type=Path, default=ROOT / "cpp/build/ecu-hub")
    parser.add_argument("--samples", type=Path, help="含已核验的 verified 模型、en.pcm 与 zh.pcm 的测试目录")
    args = parser.parse_args()
    binary = args.hub.resolve()
    mcp_presence(binary)
    automatic_access_cases(binary)
    automatic_feedback_cases(binary)
    automatic_mcp_cases(binary)
    automatic_planner_cases(binary)
    print("通过：自动模式协商、拒绝越权、确认中撤权、按键保护、画面采集时间、MCP 逐步切换和内置模型流式切换与中断。", flush=True)
    video_control_cases(binary)
    print("通过：视频控制的持有者、共享范围、帧新鲜度、去重、时间轴、安全确认与停止。", flush=True)
    cancel_planner(binary)
    privacy_cases(binary)
    print("通过：网页隐私保护、完整状态与新画面恢复、等待时停止、任务超时、旧规划作废。", flush=True)
    print("通过：MCP 版本、14 项工具、客户端连接状态和停止无输出的规划器。", flush=True)
    loopback_cases(binary)
    control_cases(binary)
    print("通过：本机服务、音频隔离、静音和时长、重定向、取消与控制连接结束。", flush=True)
    if args.samples:
        data = args.samples.resolve()
        with hub_session(binary, "whisper-local", base_url="http://192.0.2.1:8178/v1",
                         models=data / "verified", language="en") as (ws, _):
            record(ws, (data / "en.pcm").read_bytes())
            verify_task(ws, "Open the window and read the first line of the document.")
            print("通过：配置不可用时只尝试已安装的本地模型。", flush=True)
        for spec in ("parakeet:v3", "canary:180m-flash", "whisper:small", "whisper:turbo"):
            with hub_session(binary, spec, models=data / "verified", language="auto") as (ws, _):
                for lang, title in [("en", "Open the window and read the first line of the document."),
                                    ("zh", "请打开浏览器,然后查找今天的新闻。")]:
                    if lang == "zh" and not spec.startswith("whisper:"):
                        continue
                    record(ws, (data / f"{lang}.pcm").read_bytes())
                    verify_task(ws, title)
                    print("通过：", spec, lang, flush=True)


if __name__ == "__main__":
    main()
