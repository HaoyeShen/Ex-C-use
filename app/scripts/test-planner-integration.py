#!/usr/bin/env python3
"""内置规划回归。只读写临时 HOME、回环合成协议和内存中的脚本响应，无模型推理或桌面输入。"""

import argparse
import contextlib
import json
import re
import runpy
import subprocess
import threading
import time
import traceback
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

native = runpy.run_path(str(Path(__file__).with_name("test-native-session.py")))
from ecu_test_bridge import MCP, control, frame, receive, send, test_env

hub_session = native["hub_session"]
binary: Path


def text_of(request):
    texts = []
    for m in request["messages"]:
        if m.get("role") != "user":
            continue
        c = m["content"]
        if isinstance(c, str):
            texts.append(c)
        else:
            texts.extend(x["text"] for x in c if x.get("type") == "text")
    return "\n".join(texts)


def current(request):
    return text_of(request).split("[当前画面 ")[-1]


def tab_ids(request):
    return re.findall(r"\[原生控件表 table=([^ \n，]+)", current(request))


class Replay:
    def __init__(self, answer):
        self.calls = []
        self.errors = []
        self.answer = answer
        self.times = []

    def __enter__(self):
        probe = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def do_POST(self):
                try:
                    assert self.path == "/v1/chat/completions" and self.client_address[0] == "127.0.0.1"
                    n = int(self.headers["Content-Length"])
                    assert 0 < n < 8_000_000
                    request = json.loads(self.rfile.read(n))
                    probe.times.append(time.monotonic())
                    idx = len(probe.calls)
                    probe.calls.append(request)
                    answer = probe.answer(request, idx)
                    if isinstance(answer, tuple):
                        code, reason = answer
                        response = json.dumps({"error": {"message": reason}}).encode()
                        mime = "application/json"
                    else:
                        code = 200
                        response = (
                            b"data: "
                            + json.dumps({"choices": [{"delta": {"content": answer + "\n"}}]}).encode()
                            + b"\n\ndata: [DONE]\n\n"
                        )
                        mime = "text/event-stream"
                    self.send_response(code)
                    self.send_header("Content-Type", mime)
                    self.send_header("Content-Length", str(len(response)))
                    self.end_headers()
                    self.wfile.write(response)
                    self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError):
                    pass
                except (AssertionError, ValueError, TypeError, KeyError, IndexError, OSError) as ex:
                    probe.errors.append(
                        type(ex).__name__ + "@" + str(traceback.extract_tb(ex.__traceback__)[-1].lineno)
                    )
                    self.send_error(500)

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        server.daemon_threads = True
        self.server = server
        self.url = f"http://127.0.0.1:{server.server_port}/v1"
        self.th = threading.Thread(target=server.serve_forever, args=(0.03,), daemon=True)
        self.th.start()
        return self

    def __exit__(self, *exc):
        self.server.shutdown()
        self.server.server_close()
        self.th.join(2)
        assert not self.errors, self.errors


@contextlib.contextmanager
def session(probe, owner=True, cap=True, limit=8, mode="background"):
    caps = (["native.accessibility"] if cap else []) if isinstance(cap, bool) else cap
    with hub_session(
        binary,
        hello={
            "mode": mode,
            "capture": "app",
            "target_app": "ECUTest",
            "max_consecutive_refusals": limit,
            "confirmations": True,
            "capabilities": caps,
        },
        planner_url=probe.url,
        owner=owner,
    ) as (ws, sock):
        sync(ws)
        yield ws, sock


def sync(ws):
    assert ws.ping().wait(3)


def start(ws, title="WPin 合成用例"):
    send(ws, "input.text.append", text=title)


def limits(ws, n):
    send(ws, "session.settings", max_consecutive_refusals=n)
    sync(ws)


def nextmsg(ws, end):
    msg = json.loads(ws.recv(timeout=max(0.01, end - time.monotonic())))
    assert msg["type"] != "error"
    return msg["type"], msg["data"]


WINDOW = {
    "id": 105,
    "app": "ECUTest",
    "title": "Synthetic",
    "app_id": "local.fixture.ecu",
    "bounds": [0, 0, 800, 600],
}
BUTTON = {"n": 7, "role": "AXButton", "title": "Apply", "x": 30, "y": 70, "w": 90, "h": 30, "enabled": True}
TEXT = {
    "n": 8,
    "role": "AXTextField",
    "placeholder": "Input",
    "value": "NEVER_INCLUDE_FIELD_VALUE",
    "x": 35,
    "y": 123,
    "w": 160,
    "h": 37,
}


def answer_ax(ws, q, tid, elements=None, frame_seq=None):
    data = {"query_id": q["query_id"], "frame": [800, 600], "elements": []}
    if q["kind"] == "native_windows":
        data["native_windows"] = [WINDOW]
    else:
        assert q["kind"] == "native_controls" and q["window_id"] == WINDOW["id"]
        data.update(
            selected_window=WINDOW,
            native_table={
                "table": tid,
                "frame_seq": frame_seq if frame_seq is not None else q["frame_seq"],
                "frame": [800, 600],
                "elements": elements if elements is not None else [BUTTON, TEXT],
            },
        )
    send(ws, "ax.result", **data)


def receipt(ws, c, ok=True, err=None, via="none"):
    r = {"cmd_id": c["cmd_id"], "ok": ok}
    if not ok:
        r.update(error=err, observed={"via": via})
    send(ws, "computer.command.results", results=[r])


def drain(ws, on_ax=None, on_cmd=None, timeout=9):
    end = time.monotonic() + timeout
    info = {"ax": [], "cmd": [], "say": [], "turns": [], "last": {}, "refresh": 0}
    while time.monotonic() < end:
        event, d = nextmsg(ws, end)
        if event == "ax.query":
            info["ax"].append(d["kind"])
            if on_ax:
                on_ax(ws, d)
        elif event == "computer.commands":
            for c in d["cmds"]:
                assert c.get("mode") in ("background", "guide", "dry-run")
                info["cmd"].append(c)
                if on_cmd:
                    on_cmd(ws, c, len(info["cmd"]))
                else:
                    raise AssertionError("unexpected delivery")
        elif event == "say":
            info["say"].append(d["text"])
        elif event == "media.frame.refresh":
            info["refresh"] += 1
        elif event == "confirm.request":
            raise AssertionError("unexpected confirmation, no approval")
        elif event == "task.updated":
            info["turns"].append(d.get("turns", 0))
            if d["state"] != "active":
                info["last"] = d
                return info
    raise TimeoutError()


@contextlib.contextmanager
def live_mcp(sock):
    home = Path(sock).parents[1]
    env = dict(test_env(home), EX_C_USE_PORT="18765")
    with subprocess.Popen(
        [binary.with_name("ecu-mcp"), "--client", "fixture"],
        env=env,
        cwd=home,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
    ) as proc:
        try:
            g = MCP(proc)
            seq = g.request(
                "initialize",
                {
                    "protocolVersion": "2025-03-26",
                    "capabilities": {},
                    "clientInfo": {"name": "qa", "version": "1"},
                },
            )
            assert g.reply(seq)["serverInfo"]["name"] == "ex_c_use"
            g.request("notifications/initialized")
            assert len(g.reply(g.request("tools/list"))["tools"]) == 14
            yield g
        finally:
            proc.stdin.close()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3)


# Synthetic, loopback-only Chrome fixture. It accepts only the three physical
# actions in their exact order, never opens a window or submits a real URL.
WEB_URL = "https://example.org"
OPEN_TASK = "在 Chrome 里输入网址 https://example.org 打开网站。"
NAVIGATION = ["press cmd+l", 'type "https://example.org"', "press return"]


def browser_turns(
    sequence, *, expected, state="done", reject=0, task=OPEN_TASK, guarded=True, target="Google Chrome"
):
    with (
        Replay(lambda r, i: sequence[i] if i < len(sequence) else 'note "unexpected"') as rp,
        hub_session(
            binary,
            hello={
                "mode": "background",
                "capture": "app",
                "target_app": target,
                "confirmations": True,
                "capabilities": (
                    ["browser.address-guard", "native.accessibility"]
                    if guarded and task == OPEN_TASK and target == "Google Chrome"
                    else (["browser.address-guard"] if guarded else [])
                ),
            },
            planner_url=rp.url,
            owner=True,
        ) as (ws, sock),
    ):
        sync(ws)
        started = control(
            sock, "run_task", provider="openai:gpt-6-luna", text=task, max_seconds=7, max_turns=6
        )
        seq = 7
        received = []
        end = time.monotonic() + 8
        while True:
            kind, d = nextmsg(ws, end)
            assert kind != "ax.query", "受保护的单网址任务不应等待整窗控件表"
            if kind == "computer.commands":
                assert d["turn"] == "task:" + str(started["value"]["task_id"]) and not d.get(
                    "control_active"
                )
                assert len(d["cmds"]) == 1
                c = d["cmds"][0]
                i = len(received)
                assert i < len(expected) and c["line"] == expected[i] and c["mode"] == "background"
                if i and task == OPEN_TASK and guarded:
                    assert (
                        c["browser_guard"] == ("fill" if i == 1 else "submit")
                        and c["browser_url"] == WEB_URL
                    )
                    assert WEB_URL not in json.dumps(c["activity"])
                    assert c["frame_seq"] == seq
                else:
                    assert not ({"browser_guard", "browser_url"} & c.keys())
                received.append(c["line"])
                if reject == len(received):
                    receipt(ws, c, False, "stale_target")
                    continue
                send(
                    ws,
                    "computer.command.results",
                    results=[{"cmd_id": c["cmd_id"], "ok": True, "feedback_after": time.monotonic()}],
                )
                seq += 1
                frame(ws, seq, b"new-image-" + bytes([seq]))
            elif kind == "media.frame.refresh":
                seq += 1
                frame(ws, seq, b"fresh-" + bytes([seq]))
            elif kind == "task.updated" and d["state"] != "active":
                assert d["state"] == state
                break
            elif kind in ("confirm.request", "error"):
                raise AssertionError(kind)
        assert received == expected and len(rp.calls) == len(sequence) and not rp.errors
        if state == "done" and task == OPEN_TASK:
            # A streamed done cannot verify its own click, even after a receipt.
            assert sequence[-1].startswith("done") and len(rp.calls) > 1
        return rp.calls


def browser():
    focus, fill, submit = NAVIGATION
    all_lines = "\n".join(NAVIGATION)
    done = 'done "verified"'
    blocked = 'note "blocked"'
    browser_turns([all_lines + "\n" + done, done], expected=NAVIGATION)
    steps = browser_turns([focus, fill, submit, done], expected=NAVIGATION)
    prompts = [r["messages"][0]["content"] for r in steps]
    assert focus in prompts[0] and submit in prompts[0]
    assert "已聚焦地址栏" in prompts[1] and focus not in prompts[1] and submit in prompts[1]
    assert "尚未提交" in prompts[2] and 'type "' not in prompts[2] and submit in prompts[2]
    assert "回车已发送" in prompts[3] and "禁止任何输入" in prompts[3]
    assert not any(line in prompts[3] for line in NAVIGATION)
    browser_turns([focus + "\n" + fill, submit, done], expected=NAVIGATION)
    browser_turns([focus, fill + "\n" + submit, done], expected=NAVIGATION)
    browser_turns([all_lines], expected=NAVIGATION[:2], reject=2, state="stopped")
    browser_turns([all_lines], expected=NAVIGATION, reject=3, state="stopped")
    browser_turns([all_lines, submit, done], expected=NAVIGATION)
    browser_turns(
        [focus + '\ntype "https://wrong.invalid"\n' + submit, blocked], expected=[focus], state="stopped"
    )
    browser_turns([focus, submit + "\n" + done, blocked], expected=[focus], state="stopped")
    browser_turns([focus, fill, done, blocked], expected=[focus, fill], state="stopped")
    browser_turns([all_lines, fill + "\n" + submit, submit, done], expected=NAVIGATION, guarded=False)
    browser_turns(
        [focus, fill, submit],
        expected=[focus, fill],
        state="stopped",
        task="在 Chrome 地址栏只填写 https://example.org ，不要按回车。",
    )
    browser_turns(
        [focus, 'type "https://example.org\\n"'],
        expected=[focus],
        state="stopped",
        task="Chrome 只输入 https://example.org 不要提交",
    )
    browser_turns(["press return extra\npress return", blocked], expected=[], state="stopped")
    for key in ("press return", "press cmd+return", "hold return", 'type "sample\\n"'):
        browser_turns(
            [key], expected=[], state="stopped", task="只输入示例，不要发送", target="OfflineForm"
        )
    for task in ("只输入关键词", "Only type a keyword", "DON'T HIT ENTER"):
        browser_turns([submit], expected=[], state="stopped", task=task, target="OfflineForm")
    for task in ("按下回车执行搜索", "不只输入，还要按回车", "Not only type it, also press Return"):
        browser_turns([submit, done], expected=[submit], task=task, target="OfflineForm")
    return "完整、分轮、漏步、跨轮重试、焦点失效、跨应用仅填写、旧客户端、动作后核对"


def decisions():
    task = "检查摘要，确认两个目标都完成"
    steps = browser_turns(
        ["observe", "observe", 'done "ok"'], expected=[], task=task, guarded=False, target="OfflineForm"
    )
    prompts = [r["messages"][0]["content"] for r in steps]
    for prompt in prompts:
        assert "第一个未完成" in prompt and "仅共享一个应用" in prompt and "回执 ok" in prompt
        assert not any(key in prompt for key in ('open "', "cmd+space", "Chrome", "drive press", "press #N"))
    assert "连续重看" not in prompts[1] and "连续重看" in prompts[2] and "不重发" in prompts[2]
    steps = browser_turns(
        ['type "示例"', 'done "已填写"'], expected=['type "示例"'], task="只填写示例，不要发送", target="OfflineForm"
    )
    for r in steps:
        prompt = r["messages"][0]["content"]
        assert "只填写" in prompt and "禁用回车" in prompt and "press return" not in prompt
    with Replay(lambda r, i: "   ") as rp, session(rp, cap=False, limit=3) as (ws, _):
        start(ws)
        d = drain(ws)
        assert d["last"]["state"] == "stopped" and len(rp.calls) == 3 and not d["cmd"]
        assert "未输出有效指令" in d["last"]["notes"][0] and "回复为空" in text_of(rp.calls[1])
    return "多步目标、重复观察、单应用范围、仅填写、连续空回复上限"


def negotiation():
    # No API key or provider access. This is an HTTP 400 / SSE transcript.
    response = [
        (400, "unsupported parameter: reasoning_effort"),
        (400, "unsupported image_url.detail"),
        "observe",
        'done "verified"',
    ]
    reqs = browser_turns(response, expected=[], task="仅观察测试画面")
    assert [r.get("reasoning_effort") for r in reqs] == ["none", None, None, None]

    def details(r):
        return [
            p["image_url"].get("detail")
            for m in r["messages"]
            if isinstance(m.get("content"), list)
            for p in m["content"]
            if p.get("type") == "image_url"
        ]

    assert [details(r) for r in reqs] == [["high"], ["high"], [None], [None]]
    assert all("temperature" not in r and "max_completion_tokens" in r for r in reqs)
    refused = browser_turns(["press return", 'note "stop"'], expected=[], state="stopped")
    assert refused[0].get("reasoning_effort") == "none" and "reasoning_effort" not in refused[1]
    return "400 参数协商限本任务，拒绝后恢复默认推理"


def refusal(owner=True):
    with Replay(lambda r, i: "press #7") as rp, session(rp, owner=owner, cap=False, limit=3) as (ws, _sock):
        observed = []
        for k in (None, 1, 8, 30, 36, 0, 3) if owner else (None, 1, 30):
            if k is not None:
                limits(ws, k)
            m = len(rp.calls)
            start(ws)
            d = drain(ws, timeout=12)
            observed.append(len(rp.calls) - m)
            assert d["last"]["state"] == "stopped" and not d["cmd"]
        print("上限生效序列", observed, flush=True)
        assert observed == ([3, 1, 8, 30, 30, 8, 3] if owner else [8, 8, 8])
        return observed


def live_limit():
    with Replay(lambda r, i: "click 33 44") as rp, session(rp, cap=False, limit=8) as (ws, _sock):

        def oncmd(ws, c, i):
            if i == 1:
                limits(ws, 3)
            receipt(ws, c, False, "stale_target: test")

        start(ws)
        d = drain(ws, on_cmd=oncmd)
        print("同一任务中将 8 改成 3，实际停止次数", len(d["cmd"]), flush=True)
        assert len(d["cmd"]) == 3 and d["last"]["state"] == "stopped"
        return len(d["cmd"])


def replacement_receipts():
    marker = "FixtureHiddenString"
    for err, via, recover in [
        ("replacement_unsupported", "none", True),
        ("replacement_unsupported", "ax-value", False),
        ("replacement_unverified", "none", False),
        ("replacement_unverified", "ax-insert", False),
        ("selection_unverified", "none", False),
        ("interrupted", "pid-events", False),
    ]:
        def answer(r, i):
            if i == 0:
                return f'type "{marker}"\npress return'
            assert recover and i == 1
            assert "确认没有写入" in text_of(r) and "不要追加或提交" in text_of(r)
            return 'note "未输入，请检查编辑方式"'

        with Replay(answer) as rp, session(rp, cap=False, limit=8) as (ws, _):
            start(ws)
            d = drain(ws, on_cmd=lambda ws, c, i: receipt(ws, c, False, err, via))
            assert d["last"]["state"] == "stopped" and len(d["cmd"]) == 1
            assert len(rp.calls) == (2 if recover else 1)
            notes = str(d["last"].get("notes", []))
            assert marker not in notes
            if err == "replacement_unverified":
                assert "无法核对完整内容" in notes
    return "6 种输入回执，只有明确未写入才重新规划，回执不回显原文"


def uncertain():
    with Replay(lambda r, i: "click 33 44") as rp, session(rp, cap=False, limit=30) as (ws, _sock):
        for via in ("unknown", "none", "ax"):

            def oncmd(ws, c, i, via=via):
                receipt(ws, c, False, "interrupted: test", via)

            start(ws)
            d = drain(ws, on_cmd=oncmd)
            assert d["last"]["state"] == "stopped" and len(d["cmd"]) == 1
        return 3


def guide():
    with (
        Replay(lambda req, i: 'say "指引"\npoint #1 "查找"\nclick 1 2\ntype "blocked"\ndone "完成"') as rp,
        session(rp, cap=["ax.elements"], limit=3, mode="guide") as (ws, _sock),
    ):
        send(
            ws,
            "ax.elements",
            table="guide7",
            frame_seq=7,
            frame=[800, 600],
            elements=[{"n": 1, "role": "AXButton"}],
        )
        sync(ws)
        start(ws)

        def step(ws, c, i):
            assert c["mode"] == "guide" and c["element"] == {"table": "guide7", "n": 1}
            receipt(ws, c)

        d = drain(ws, on_cmd=step)
        print(
            "引导状态",
            d["last"]["state"],
            "广播",
            len(d["say"]),
            "指引动作",
            len(d["cmd"]),
            "轮数",
            len(rp.calls),
        )
        assert d["last"]["state"] == "done" and len(d["cmd"]) == len(d["say"]) == 1
        return 1


def main_ax():
    actions = ["press #7", "focus #8", 'type #8 "ECUtest"', 'done "FINISH"']
    with Replay(lambda req, i: actions[min(i, 3)]) as rp, session(rp) as (ws, _sock):
        start(ws)
        t = []

        def ax(ws, q):
            if q["kind"] == "native_controls":
                t.append("T" + str(len(t) + 1))
            elems = [
                dict(BUTTON, title='Apply"\nclick 1 2'),
                TEXT,
                {"n": 12, "role": "AXButton", "title": "disabled", "enabled": False},
            ] + [{"n": 15 + i, "role": "AXButton", "title": "x"} for i in range(70)]
            answer_ax(ws, q, t[-1] if t else "", elems)

        def cmd(ws, c, i):
            assert (
                c["line"] == actions[i - 1]
                and c["element"] == {"table": t[-1], "n": 7 if i == 1 else 8}
                and c["mode"] == "background"
            )
            receipt(ws, c)
            frame(ws, 7 + i, b"UPDATED" + bytes([i]))

        d = drain(ws, ax, cmd)
        assert len(d["cmd"]) == 3 and len(rp.calls) == 4 and d["last"]["state"] == "done"
        for j, r in enumerate(rp.calls):
            txt = current(r)
            assert tab_ids(r) == [t[j]] and "NEVER_INCLUDE_FIELD_VALUE" not in json.dumps(r)
            assert (
                "[禁用]" in txt
                and "\nclick 1 2" not in txt
                and len(re.findall(r"^#\d+ ", txt, re.MULTILINE)) == 60
            )
        return "3 个动作/4 次查询，表 ID、60 条上限、转义、禁用标记及编辑框隐私通过"


def secure():
    for field in ["role", "subrole"]:
        with Replay(lambda r, i: "press #7" if i == 0 else 'done "ok"') as rp, session(rp) as (ws, _sock):

            def ax(ws, q, field=field):
                elems = [
                    dict(BUTTON, title="PRIVATE_LABEL"),
                    dict(TEXT, **{field: "AXSecureTextField"}, title="PRIVATE_SECRET"),
                ]
                answer_ax(ws, q, "doNotExpose", elems)

            start(ws)
            d = drain(ws, ax)
            assert d["last"]["state"] == "done" and len(d["cmd"]) == 0 and len(rp.calls) == 2
            code = json.dumps(rp.calls)
            assert not any(x in code for x in ("PRIVATE_", "doNotExpose", "NEVER_INCLUDE_FIELD_VALUE"))
            assert all(not tab_ids(r) and "image_url" in json.dumps(r) for r in rp.calls)
    return "role/subrole 均被阻断，零投递，回落带图且未携带控件信息"


def refuse_reset():
    with (
        Replay(
            lambda r, i: ["press #7", "press #7", "press #7", "press #7", "press #7", 'done "ok"'][
                min(i, 5)
            ]
        ) as rp,
        session(rp, limit=3) as (ws, _sock),
    ):
        t = []

        def ax(ws, q):
            if q["kind"] == "native_controls":
                t.append("tab" + str(len(t)))
            answer_ax(ws, q, t[-1] if t else "")

        def cmd(ws, c, i):
            assert c["element"]["table"] == t[-1]
            if i == 3:
                receipt(ws, c)
                frame(ws, 8, b"fresh")
            else:
                receipt(ws, c, False, "stale_table")

        start(ws)
        d = drain(ws, ax, cmd)
        assert len(d["cmd"]) == 5 and len(t) == 6 and d["last"]["state"] == "done"
        return 5


def timeout_ax():
    durations = []
    for which in ["native_windows", "native_controls"]:
        with Replay(lambda r, i: 'done "ok"') as rp, session(rp) as (ws, _sock):

            def ax(ws, q, which=which):
                if q["kind"] != which:
                    answer_ax(ws, q, "tid")

            t0 = time.monotonic()
            start(ws)
            d = drain(ws, ax)
            ms = (rp.times[0] - t0) * 1e3
            durations.append(round(ms))
            assert d["last"]["state"] == "done" and not tab_ids(rp.calls[0]) and ms < 2200
    return durations


def mcp_setup(ws, mcp, table="ext", active=True):
    if active:
        seq = mcp.start("step", lines=["click 21 22"], expected_seq=7, after_ms=0)
        msg = receive(ws, "computer.commands")
        assert msg["control_active"]
        receipt(ws, msg["cmds"][0])
        assert mcp.finish(seq)["results"][0].endswith("(ok)")
    seq = mcp.start("controls", window_id=105)
    q = receive(ws, "ax.query")
    answer_ax(ws, q, table)
    assert mcp.finish(seq)["native_table"]["table"] == table


def verify_external(ws, mcp, table="ext"):
    seq = mcp.start("step", lines=["press #7"], expected_table=table, after_ms=0)
    try:
        c = receive(ws, "computer.commands", timeout=1)["cmds"][0]
    except TimeoutError:
        val = mcp.reply(seq)
        assert "stale_table" in json.dumps(val)
        return False
    assert c["element"] == {"n": 7, "table": table}
    receipt(ws, c)
    assert mcp.finish(seq)["results"][0].endswith("(ok)")
    return True


def parallel(timing):
    with Replay(lambda r, i: 'done "ok"') as rp, session(rp) as (ws, sock), live_mcp(sock) as ext:
        queries = []
        if timing == "during":
            start(ws)
            q = receive(ws, "ax.query")
            assert q["kind"] == "native_windows"
            answer_ax(ws, q, "")
            late = receive(ws, "ax.query")
            assert late["kind"] == "native_controls"
            mcp_setup(ws, ext)
            answer_ax(ws, late, "internal")
        else:
            mcp_setup(ws, ext, active=timing == "before")
            start(ws)

        def ax(ws, q):
            queries.append(q["kind"])
            answer_ax(ws, q, "internal")

        d = drain(ws, ax)
        assert d["last"]["state"] == "done"
        ok = verify_external(ws, ext)
        print(
            "外部并发",
            timing,
            "后发查询数",
            len(queries),
            "内置提示含表",
            bool(tab_ids(rp.calls[0])),
            "外部原表有效",
            ok,
            flush=True,
        )
        assert ok and not queries and not tab_ids(rp.calls[0])
        return ok


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--hub", type=Path, default=native["ROOT"] / "cpp/build/ecu-hub")
    binary = parser.parse_args().hub.resolve()
    cases = {
        "guide": guide,
        "owner": refusal,
        "nonowner": lambda: refusal(False),
        "live-limit": live_limit,
        "interrupted": uncertain,
        "replacement": replacement_receipts,
        "planner-ax": main_ax,
        "secure": secure,
        "stale-reset": refuse_reset,
        "mcp-first": lambda: parallel("before"),
        "mcp-late": lambda: parallel("during"),
        "mcp-controls": lambda: parallel("controls-only"),
        "ax-timeout": timeout_ax,
    }
    cases.update(browser=browser, decisions=decisions, negotiation=negotiation)
    for name, fn in cases.items():
        result = fn()
        print(name, "通过", result, flush=True)
