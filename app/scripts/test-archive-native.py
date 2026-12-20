"""只用隔离的原生服务、MCP 进程和合成 AX 客户端验证窗口与控件。"""
import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ecu_test_bridge import HUB, frame, mcp_session, receive, send


FIRST = dict(id=101, app="Fixture", app_id="local.fixture", title="示例一", bounds=[0, 0, 400, 300])
SECOND = dict(id=202, app="Fixture2", app_id="local.fixture2", title="示例二", bounds=[400, 0, 300, 200])
BUTTON = dict(n=1, role="AXButton", id="standard", title="确定", x=20, y=20, w=80, h=40)
SECRET = "fixture-must-never-appear"
PROTECTED = dict(n=2, role="AXSecureTextField", value=SECRET)


def sync(ws):
    assert ws.ping().wait(2)


def query(ws, mcp, window=None):
    name = "controls" if window else "windows"
    seq = mcp.start(name, **({"window_id": window["id"]} if window else {}))
    request = receive(ws, "ax.query", reject=("computer.commands",))
    assert request["kind"] == "native_" + name
    assert request.get("window_id") == (window["id"] if window else None)
    return seq, request


def respond(ws, q, **fields):
    send(ws, "ax.result", query_id=q["query_id"], frame=[800, 600], elements=[], **fields)


def table(q, label, *elements):
    return dict(table=label, elements=list(elements or [BUTTON]), frame_seq=q["frame_seq"], frame=[800, 600])


def controls(ws, gateway, window, name):
    seq, q = query(ws, gateway, window)
    respond(ws, q, selected_window=window, native_table=table(q, name))
    response = gateway.finish(seq)
    assert response["selected_window"] == window
    assert response["native_table"]["elements"] == [BUTTON]
    return response["native_table"]["table"]


def stale(gateway, label):
    error = gateway.call("step", lines=["press #1"], expected_table=label, after_ms=0, failure=True)
    assert "stale_table" in error, error


def run(binary):
    with mcp_session(binary, capabilities=[]) as (_, gateway):
        for name, args in [("windows", {}), ("controls", dict(window_id=101))]:
            assert "不支持" in gateway.call(name, failure=True, **args)
    with mcp_session(binary) as (ws, gateway):
        for window in (None, FIRST):
            seq, q = query(ws, gateway, window)
            respond(ws, q, native_error="辅助功能未授权")
            assert "未授权" in gateway.finish(seq, failure=True)
        print("通过 1/8　未声明能力与拒绝权限时均不返回控件。")
        seq, q = query(ws, gateway)
        send(ws, "ax.result", query_id="q_unrelated", native_windows=[SECOND])
        respond(ws, q, native_windows=[FIRST, SECOND])
        assert gateway.finish(seq)["native_windows"] == [FIRST, SECOND]
        label = controls(ws, gateway, FIRST, "a")
        seq = gateway.start("step", lines=["press #1"], expected_table=label, after_ms=0, intent="检查模拟按钮")
        batch = receive(ws, "computer.commands")
        command, = batch["cmds"]
        assert command["element"] == dict(table="a", n=1) and command["mode"] == "background"
        send(ws, "computer.command.results", results=[dict(cmd_id=command["cmd_id"], ok=True)])
        assert gateway.finish(seq)["results"][0].endswith("(ok)")
        print("通过 2/8　真实 WebSocket 查询、响应匹配、窗口和控件枚举、单次按下。")
        controls(ws, gateway, FIRST, "b")
        stale(gateway, "a")
        controls(ws, gateway, SECOND, "c")
        stale(gateway, "b")
        seq, q = query(ws, gateway, FIRST)
        respond(ws, q, selected_window=SECOND, native_table=table(q, "mismatch"))
        assert "stale_table" in gateway.finish(seq, failure=True)
        stale(gateway, "mismatch")
        stale(gateway, "c")
        print("通过 3/8　重复查询、窗口切换和返回窗口编号不符均使旧编号失效。")
    with mcp_session(binary, capture="app", target_app="local.fixture") as (ws, gateway):
        seq, q = query(ws, gateway)
        respond(ws, q, native_windows=[FIRST])
        assert gateway.finish(seq)["native_windows"] == [FIRST]
        seq, q = query(ws, gateway, SECOND)
        respond(ws, q, native_error="window_not_visible")
        assert "window_not_visible" in gateway.finish(seq, failure=True)
        assert controls(ws, gateway, FIRST, "safe") == "safe"
        print("通过 4/8　应用共享范围和越界窗口拒绝。")
        for protected in (PROTECTED, dict(PROTECTED, role="AXTextField", subrole="AXSecureTextField")):
            seq, q = query(ws, gateway, FIRST)
            respond(ws, q, selected_window=FIRST, native_table=table(q, "blocked", BUTTON, protected))
            error = gateway.finish(seq, failure=True)
            assert SECRET not in error and "受保护" in error
            stale(gateway, "blocked")
        print("通过 5/8　受保护控件的值未返回，控件表不可复用。")
        send(ws, "client.state", frames_held="secure_field")
        sync(ws)
        for name, args in [("windows", {}), ("controls", dict(window_id=101)), ("act", dict(lines=["move 1 1"]))]:
            assert gateway.call(name, failure=True, **args)
        send(ws, "client.state", frames_held=None)
        frame(ws, 8)
        sync(ws)
        print("通过 6/8　隐私暂停时拒绝枚举与输入。")
        seq, q = query(ws, gateway, FIRST)
        send(ws, "client.state", frames_held="secure_field")
        assert gateway.finish(seq, failure=True, timeout=2)
        send(ws, "client.state", frames_held=None)
        frame(ws, 9)
        respond(ws, q, selected_window=FIRST, native_table=table(q, "late"))
        sync(ws)
        stale(gateway, "late")
        print("通过 7/8　隐私暂停前的迟到回复无法恢复控件表。")
        controls(ws, gateway, FIRST, "ready")
        seq, q = query(ws, gateway, FIRST)
        stop = gateway.start("stop")
        assert gateway.finish(stop, timeout=2)["stopped"]
        assert gateway.finish(seq, failure=True, timeout=2)
        respond(ws, q, selected_window=FIRST, native_table=table(q, "stopped"))
        sync(ws)
        stale(gateway, "ready")
        stale(gateway, "stopped")
        assert controls(ws, gateway, FIRST, "after") == "after"
        print("通过 8/8　同一 MCP 进程中停止抢先完成，旧表和迟到回复均已作废。")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--hub", type=Path, default=HUB)
    run(parser.parse_args().hub.resolve())
