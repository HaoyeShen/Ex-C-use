"""使用原生程序演练 MCP、进程退出、端口发现、连续控制和画面反馈。"""
import argparse
import json
from pathlib import Path
import select
import statistics
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ecu_test_bridge import HUB, MCP, frame, mcp_session, receive, send, test_env


def discovery(binary):
    # 与 Antigravity 相同的进程和默认发现路径。父应用退出后仍使用同一条 stdio 连接。
    with TemporaryDirectory(dir="/tmp", prefix="ecu-discovery.") as temp:
        home = Path(temp)
        env = test_env(home)
        marker = home / ".ex-c-use/app-endpoint"
        with subprocess.Popen([binary.with_name("ecu-mcp"), "--client", "antigravity"], cwd=home,
                              env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as mcp:
            rpc = MCP(mcp)
            try:
                rpc.reply(rpc.request("initialize", dict(protocolVersion="2025-03-26",
                    capabilities={}, clientInfo=dict(name="WPin fixture", version="1"))))
                rpc.request("notifications/initialized")
                for _ in range(2):
                    assert "未连接" in rpc.call("decide", failure=True, questions=[])
                    with subprocess.Popen([binary, "serve", "--port", "0", "--app-provider", "fake:demo"],
                            cwd=home, env=dict(env, EX_C_USE_OWNER_TOKEN="ab"*32),
                            stdin=subprocess.PIPE, stderr=subprocess.PIPE) as hub:
                        try:
                            assert select.select([hub.stderr], [], [], 5)[0]
                            assert b"listening" in hub.stderr.readline()
                            port, inode = map(int, marker.read_text().split())
                            path = marker.parent / f"control-{port}.sock"
                            assert path.is_socket() and path.stat().st_ino == inode
                            assert marker.stat().st_mode & 0o777 == 0o600
                            assert rpc.call("decide", questions=[]) == []
                        finally:
                            hub.stdin.close()
                            try:
                                assert hub.wait(timeout=5) == 0
                            except subprocess.TimeoutExpired:
                                hub.kill()
                                raise
                    assert not path.exists() and not marker.exists()
            finally:
                mcp.stdin.close()
                assert mcp.wait(timeout=4) == 0
    print("通过　Antigravity 常驻 MCP 进程发现两次启动的服务，退出后清理地址与套接字。")


def safety_and_budget(binary):
    with mcp_session(binary) as (ws, gateway):
        for name, action, held, prompt in [
            ("搜索", "press return", [], False),
            ("发送", "press return", [], True),
            ("删除", "press space", [], True),
            ("搜索", "press cmd+return", [], True),
            ("搜索", "press return", ["cmd"], True),
        ]:
            send(ws, "client.state", ax_focus=dict(title=name), held=held)
            assert ws.ping().wait(2)
            seq = gateway.start("step", lines=[action], after_ms=0)
            if prompt:
                confirmation = receive(ws, "confirm.request", reject=("computer.commands",))
                send(ws, "confirm.reply", confirm_id=confirmation["confirm_id"], approved=False)
                assert gateway.finish(seq)["results"][0].endswith("(cancelled)")
            else:
                cmd, = receive(ws, "computer.commands", reject=("confirm.request",))["cmds"]
                send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
                assert gateway.finish(seq)["results"][0].endswith("(ok)")
        assert gateway.call("stop", completed=True)["completed"]
        receive(ws, "computer.label.updated", reject=("computer.commands",))
    print("通过　搜索框回车、敏感按钮确认、组合键保护和取消后的零投递。")

    with mcp_session(binary, fixture="wait 1") as (ws, gateway):
        ticket = gateway.call("run_task", text="多轮等待测试", max_turns=12, max_seconds=12)
        for _ in range(12):
            cmd, = receive(ws, "computer.commands")["cmds"]
            assert cmd["line"] == "wait 1"
            send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
        for _ in range(10):
            event = receive(ws, "task.updated", reject=("computer.commands",))
            if event["state"] != "active":
                break
        detail = gateway.call("task_status", id=ticket["id"])
        assert detail["turns"] == 12 and detail["state"] == "failed", detail
        assert "12" in detail["notes"][0]
    print("通过　同一模拟画面可跨越十轮任务，显式轮数限制生效。")


def command_receipts(binary):
    with mcp_session(binary) as (ws, gateway):
        single = gateway.start("step", lines=['type "synthetic-private-marker"'], after_ms=0)
        cmd, = receive(ws, "computer.commands")["cmds"]
        ack = dict(cmd_id=cmd["cmd_id"], ok=True)
        send(ws, "computer.command.results", results=[ack, dict(ack, ok=False)])
        report = receive(ws, "clock.report")
        assert report.keys() == {"cmd_id", "disp"} and report["cmd_id"] == cmd["cmd_id"], report
        assert report["disp"] >= 0 and gateway.finish(single)["executed"]

        batch = gateway.start("step", lines=["move 12 18", "move 16 20"], after_ms=0)
        first, second = receive(ws, "computer.commands")["cmds"]
        # A distinct early reply is timed on receipt, even though the worker
        # will collect the command results in dispatch order.
        send(ws, "computer.command.results", results=[dict(cmd_id=second["cmd_id"], ok=True)])
        assert ws.ping().wait(2)
        time.sleep(.025)
        send(ws, "computer.command.results", results=[dict(cmd_id=first["cmd_id"], ok=True)])
        reports = [receive(ws, "clock.report") for _ in range(2)]
        assert [r["cmd_id"] for r in reports] == [first["cmd_id"], second["cmd_id"]]
        assert all(r.keys() == {"cmd_id", "batch_ms"} for r in reports), reports
        assert reports[0]["batch_ms"] > reports[1]["batch_ms"] + 15, reports
        assert gateway.finish(batch)["results"] == ["move 12 18 (ok)", "move 16 20 (ok)"]

        confirmed = gateway.start("step", lines=["press cmd+return"], after_ms=0)
        confirmation = receive(ws, "confirm.request", reject=("clock.report",))
        send(ws, "confirm.reply", confirm_id=confirmation["confirm_id"], approved=True)
        cmd, = receive(ws, "computer.commands")["cmds"]
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
        report = receive(ws, "clock.report")
        assert report.keys() == {"cmd_id", "disp"} and report["cmd_id"] == cmd["cmd_id"]
        assert gateway.finish(confirmed)["executed"]

        canceled = gateway.start("step", lines=["move 21 22"], after_ms=0)
        cmd, = receive(ws, "computer.commands")["cmds"]
        gateway.call("stop")
        receive(ws, "computer.label.updated", reject=("clock.report",))
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
        assert "cancelled" in gateway.finish(canceled)["results"][0]
        assert ws.ping().wait(2)
        # An unrelated query produces an event on the same ordered socket,
        # allowing us to assert that the canceled command sent no clocks.
        query = gateway.start("windows")
        reply = receive(ws, "ax.query", reject=("clock.report",))
        send(ws, "ax.result", query_id=reply["query_id"], ok=True, windows=[])
        gateway.finish(query)
    print("通过　单条、确认、批量乱序、重复与取消回执，计时只提供对应命令与已测字段。")


def conditional_observe(binary):
    with mcp_session(binary) as (ws, gateway):
        pending = gateway.start("observe", if_seq=7, wait_ms=500)
        time.sleep(.02)
        for seq in range(8, 19):
            frame(ws, seq)
        assert ws.ping().wait(2)
        frame(ws, 19, b"CHANGED")
        answer = gateway.finish(pending)
        assert not answer["unchanged"] and answer["seq"] == 19
        timeout = gateway.call("observe", if_seq=19, wait_ms=20)
        assert timeout["unchanged"] and timeout["seq"] == 19
        assert gateway.call("observe", failure=True, wait_ms=20)

        in_flight = gateway.start("step", lines=["move 15 20"], expected_seq=19, after_ms=0)
        cmd, = receive(ws, "computer.commands")["cmds"]
        pending = gateway.start("observe", if_seq=19, wait_ms=500)
        frame(ws, 20, b"DURING_INPUT")
        assert gateway.finish(pending)["seq"] == 20
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
        assert gateway.finish(in_flight)["executed"]

        pending = gateway.start("observe", if_seq=20, wait_ms=1500)
        # Give the isolated request a short time to reach its condition wait.
        time.sleep(.025)
        gateway.call("stop")
        assert "观察已停止" in gateway.finish(pending, failure=True, timeout=.5)
    print("通过　条件观察跳过未变画面，支持超时、并行观察与抢占停止。")


def event_driven_feedback(binary):
    # Exercise a real stdio client, including the second image that arrives
    # after the compositing grace period. Only synthetic pixels leave this test.
    with mcp_session(binary) as (ws, gateway):
        for extra in ({"wait_for_change": 1}, {"wait_for_change": True, "after_ms": 0},
                      {"after_ms": 2**32 + 1}):
            assert gateway.call("step", lines=["click 10 20"], failure=True, **extra)
        pending = gateway.start("step", lines=["click 40 50"], expected_seq=7,
                                wait_for_change=True, after_ms=1000)
        cmd, = receive(ws, "computer.commands")["cmds"]
        assert cmd["feedback_frame"] and cmd["line"] == "click 40 50"
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True,
                                                            feedback_after=time.monotonic())])
        frame(ws, 8)
        assert ws.ping().wait(2)
        time.sleep(.09)  # Simulated load, well past the ordinary 38 ms grace period.
        frame(ws, 9, b"LOADED")
        out = gateway.finish(pending)
        assert out["seq"] == 9 and out["fresh_frame"] and out["changed"]
        pending = gateway.start("step", lines=["move 50 60"], expected_seq=out["seq"],
                                wait_for_change=True, after_ms=1500)
        cmd, = receive(ws, "computer.commands")["cmds"]
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
        frame(ws, 10, b"LOADED")
        assert ws.ping().wait(2)
        time.sleep(.02)
        assert gateway.finish(gateway.start("stop"), timeout=1)["stopped"]
        assert not gateway.finish(pending, timeout=1)["fresh_frame"]

    # The shell fixture writes one literal line; it cannot run an inference engine.
    with mcp_session(binary, fixture="wait 1") as (ws, gateway):
        task = gateway.call("run_task", text="测试任务状态通知", max_turns=2, max_seconds=10)
        cmd, = receive(ws, "computer.commands")["cmds"]
        first = gateway.call("task_status", id=task["id"], after_turn=0, wait_ms=2000)
        assert first["turns"] == 1 and first["state"] == "active"
        pending = gateway.start("task_status", id=task["id"], after_turn=1, wait_ms=4000)
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
        cmd, = receive(ws, "computer.commands")["cmds"]
        assert gateway.finish(pending, timeout=1)["turns"] == 2
        pending = gateway.start("task_status", id=task["id"], wait_ms=5000)
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
        assert gateway.finish(pending, timeout=1)["state"] == "failed"
        again = gateway.start("task_status", id=task["id"], wait_ms=5000)
        assert gateway.finish(again, timeout=1)["state"] == "failed"
    print("通过　延迟跳转只回一次图，停止可打断等待，内置任务按轮次和终态唤醒。")


def run(binary):
    discovery(binary)
    safety_and_budget(binary)
    command_receipts(binary)
    conditional_observe(binary)
    event_driven_feedback(binary)
    with mcp_session(binary) as (ws, gateway):
        def command(tool, line, **args):
            seq = gateway.start(tool, lines=[line], **args)
            batch = receive(ws, "computer.commands", reject=("confirm.request",))
            cmd, = batch["cmds"]
            assert cmd["line"] == line and batch["control_active"]
            send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
            return seq, cmd

        info = gateway.call("observe")
        assert info["seq"] == 7 and info["planner"] == "client" and (info["width"], info["height"]) == (800, 600)
        frame(ws, 8)
        assert ws.ping().wait(2)
        same = gateway.reply(gateway.start("observe", if_seq=7))
        assert len(same["content"]) == 1 and json.loads(same["content"][0]["text"])["unchanged"]
        click = "click 100 144"
        assert "stale_frame" in gateway.call("step", failure=True, lines=[click], expected_seq=7)
        assert gateway.call("step", failure=True, lines=[])
        assert gateway.call("step", failure=True, lines=[click], after_ms=-1)
        drag = "drag 120 160 120 100"
        assert gateway.call("step", failure=True, lines=[drag], drag_hz=241)
        actions = ["scroll 100 144 0 120", drag, "scroll 110 144 0 120"] * 2 + [click]
        for seq, line in enumerate(actions, 9):
            args = {"drag_hz": 60} if line == drag else {}
            req, cmd = command("step", line, after_ms=70, **args)
            assert cmd["feedback_frame"]
            if line == drag:
                assert cmd["drag_hz"] == 60
            frame(ws, seq)
            value = gateway.finish(req)
            assert value["fresh_frame"] and not value["changed"] and value["seq"] == seq, value
        print("通过　旧帧与错误参数被拒绝，连续手势和点击在相同画面下每步只投递一次。")

        req, _ = command("step", click, after_ms=400)
        receive(ws, "media.frame.refresh", reject=("computer.commands",))
        frame(ws, 16, b"UPDATED_IMAGE")
        answer = gateway.finish(req)
        assert answer["fresh_frame"] and answer["changed"] and answer["seq"] == 16
        req, _ = command("step", click, after_ms=80)
        assert not gateway.finish(req, timeout=2)["fresh_frame"]
        samples = []
        for i in range(55):
            start = time.perf_counter()
            req, cmd = command("step", click, after_ms=0)
            assert not cmd.get("feedback_frame")
            assert gateway.finish(req)["results"][0].endswith("(ok)")
            if i >= 5:
                samples.append((time.perf_counter() - start) * 1_000)
        print("通过　丢帧刷新和超时不重复投递。原生 stdio 往返 50 次，"
              f"中位数 {statistics.median(samples):.3f} ms，P95 {sorted(samples)[47]:.3f} ms。")
        assert gateway.call("stop", completed=True)["completed"]
        assert receive(ws, "computer.label.updated", reject=("computer.commands",))["label"] == "Listening"
        ws.close()
        assert gateway.call("observe", failure=True)
    print("通过　完成后交还控制，客户端断开后拒绝观察。")

    script = 'say "指引"\npoint #1 "查找"\nclick 1 2\ntype "不可投递"\ndone "完成"\n'
    with mcp_session(binary, mode="guide", fixture=script, capabilities=["ax.elements"]) as (ws, gateway):
        send(ws, "ax.elements", table="guide7", frame_seq=7, frame=[800, 600], elements=[dict(n=1, role="AXButton")])
        assert ws.ping().wait(2)
        assert "引导" in gateway.call("act", failure=True, lines=[click])
        send(ws, "input.text.append", text="查找输入框")
        assert receive(ws, "say")["text"] == "指引"
        cmd, = receive(ws, "computer.commands")["cmds"]
        assert cmd["mode"] == "guide" and cmd["element"] == {"table": "guide7", "n": 1}
        send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
        for _ in range(10):
            event = receive(ws, "task.updated", reject=("computer.commands",))
            if event["state"] != "active":
                assert event["state"] == "done", event
                break
        else:
            raise AssertionError("引导任务未结束")
    print("通过　引导模式只发送语音和当前画面的标注，不发送点击和输入。")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--hub", type=Path, default=HUB)
    run(parser.parse_args().hub.resolve())
