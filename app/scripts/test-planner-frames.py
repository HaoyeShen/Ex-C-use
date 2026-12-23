#!/usr/bin/env python3
"""内置规划和独立 point 的帧绑定回归。只用临时 HOME、回环脚本应答和合成画面。"""
import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import runpy
import struct
import threading
import time

# 复用同一隔离会话和协议工具。初始画面是序号 7 的 800×600 SYNTHETIC_IMAGE。
native = runpy.run_path(str(Path(__file__).with_name("test-native-session.py")))
from ecu_test_bridge import control, frame, receive, send


@contextmanager
def scripted(binary, *answers):
    arrived, resume = threading.Event(), threading.Event()
    prompts = []

    class Planner(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            assert self.path == "/v1/chat/completions"
            prompts.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            arrived.set()
            assert resume.wait(4)
            index = len(prompts) - 1
            line = answers[index] if index < len(answers) else 'note "多余请求"'
            payload = json.dumps({"choices": [{"delta": {"content": line + "\n"}}]})
            body = f"data: {payload}\n\ndata: [DONE]\n\n".encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    with ThreadingHTTPServer(("127.0.0.1", 0), Planner) as server:
        local = f"http://127.0.0.1:{server.server_port}/v1"
        thread = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
        thread.start()
        try:
            hello = dict(mode="background", confirmations=True, capture="app", target_app="Synthetic")
            with native["hub_session"](binary, hello=hello, planner_url=local, owner=True) as (ws, sock):
                assert ws.ping().wait(2)
                yield ws, sock, prompts, arrived, resume
        finally:
            resume.set()
            server.shutdown()
            thread.join(2)


def finish(ws):
    until = time.monotonic() + 4
    while time.monotonic() < until:
        task = receive(ws, "task.updated", until - time.monotonic(), reject=("computer.commands",))
        if task["state"] != "active":
            return task["state"]
    raise TimeoutError("未收到任务终态")


def frame_binding(binary):
    for case in ("retained", "heartbeat", "moved_back", "no_feedback"):
        answers = ['click 10 20', 'done "已核对"']
        if case == "moved_back":
            answers.insert(1, "click 80 90")
        with scripted(binary, *answers) as (ws, _, prompts, arrived, resume):
            send(ws, "input.text.append", text="测试观察帧绑定")
            assert arrived.wait(3)
            last = 8 if case in ("retained", "no_feedback") else 150
            for seq in range(8, last + 1):
                if case == "moved_back" and seq == 8:
                    send(ws, "media.frame.meta", seq=seq, width=800, height=600, region=[40, 80, 800, 600])
                    ws.send(struct.pack(">BdI", 1, time.monotonic(), seq) + b"MOVED")
                else:
                    frame(ws, seq, b"DIFFERENT" if case == "retained" else b"SYNTHETIC_IMAGE")
            assert ws.ping().wait(2)
            resume.set()
            envelope = receive(ws, "computer.commands")
            cmd, = envelope["cmds"]
            assert cmd["line"] == answers[-2]
            assert cmd["seq"] == cmd["frame_seq"] == envelope["frame_seq"] == (7 if last == 8 else last)
            # 客户端未提供 feedback_after。输入中途和上轮截图均不能证明操作完成。
            frame(ws, last + 1, b"DURING")
            send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
            receive(ws, "media.frame.refresh", reject=("computer.commands",))
            if case == "no_feedback":
                assert finish(ws) != "done" and len(prompts) == 1
            else:
                frame(ws, last + 2, b"FINAL")
                assert finish(ws) == "done" and len(prompts) == len(answers)
                assert base64.b64encode(b"FINAL").decode() in json.dumps(prompts[-1]["messages"][-1])


def own_dimensions(binary):
    with scripted(binary, 'done "完成"') as (ws, _, prompts, arrived, resume):
        ws.send(struct.pack(">BdI", 1, time.monotonic(), 8) + b"PENDING")
        send(ws, "input.text.append", text="测试本帧尺寸")
        assert not arrived.wait(.25)
        send(ws, "media.frame.meta", seq=8, width=1111, height=630)
        resume.set()
        assert finish(ws) == "done" and len(prompts) == 1
        assert "1111x630" in json.dumps(prompts[0], ensure_ascii=False).replace("×", "x")


def confirmed_dispatch(binary):
    for expired in (False, True):
        with scripted(binary, "press cmd+q", 'done "重观"') as (ws, sock, prompts, _, resume):
            resume.set()
            assert "value" in control(sock, "run_task", text="确认后再验证", max_seconds=1 if expired else 5)
            request = receive(ws, "confirm.request", reject=("computer.commands",))
            if expired:
                assert request["countdown_s"] <= 1
                time.sleep(1.05)
            else:
                frame(ws, 8, b"RESIZED", width=600, height=400)
            send(ws, "confirm.reply", confirm_id=request["confirm_id"], approved=True)
            if expired:
                assert finish(ws) != "done" and len(prompts) == 1
            else:
                assert finish(ws) == "done" and len(prompts) == 2


def point_cancel(binary):
    for op, args in (("point", dict(instruction="测试")), ("act", dict(lines=['point "测试"']))):
        with scripted(binary, "move 11 13") as (ws, sock, _, arrived, resume):
            with ThreadPoolExecutor(max_workers=1) as pool:
                pending = pool.submit(control, sock, op, **args)
                assert arrived.wait(3)
                assert control(sock, "stop")["value"]["stopped"]
                resume.set()
                assert "停止" in pending.result(timeout=3)["error"]
                receive(ws, "computer.label.updated", reject=("computer.commands",))
                assert ws.ping().wait(2)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--hub", type=Path, default=native["ROOT"] / "cpp/build/ecu-hub")
    hub = parser.parse_args().hub.resolve()
    frame_binding(hub)
    own_dimensions(hub)
    confirmed_dispatch(hub)
    point_cancel(hub)
    print("通过：规划帧绑定、同图心跳、移窗恢复、回执后新帧、独立尺寸、确认超时和停止后指针撤权。")
