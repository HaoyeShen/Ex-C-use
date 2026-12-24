"""测量本机 Hub 的三步协议开销。仅合成媒体和固定回放，不启动模型、不采集桌面。"""
import argparse
import base64
import csv
import math
from pathlib import Path
import runpy
from statistics import median
import time

ROOT = Path(__file__).resolve().parents[1]
fixture = runpy.run_path(str(ROOT / "app/scripts/test-planner-integration.py"))
now = time.monotonic
SCENARIOS = ["plain", "ax", "ax_busy", "browser", "browser_busy"]


def run(binary, scenario, n, warmup):
    browser = scenario.startswith("browser")
    busy = scenario.endswith("_busy")
    app = "Google Chrome" if browser else "ECUTest"
    caps = [] if scenario == "plain" else ["native.accessibility"]
    if browser:
        caps.append("browser.address-guard")
    steps = fixture["NAVIGATION"] if browser else (
        [f"press #{7 + i}" for i in range(3)] if scenario == "ax" else [f"click {75 + 100*i} 85" for i in range(3)]
    )
    hello = dict(mode="background", capture="app", target_app=app, confirmations=True, capabilities=caps)
    window = dict(fixture["WINDOW"], app=app)
    # 64 KiB of non-image test bytes. The loop forwards this payload unchanged.
    # Assert the exact post-action sequence, not just a successful receipt.
    frames = [bytes([i + 11]) * 65536 for i in range(4)]
    images = ["data:image/jpeg;base64," + base64.b64encode(frame).decode() for frame in frames]
    sent, starts, sizes = [], [], []

    def reply(request, _):
        i = len(starts)
        starts.append(now())
        assert i == len(sent) and i <= 3 and request["model"] == "gpt-6-luna"
        parts = request["messages"][-1]["content"]
        assert [p["image_url"]["url"] for p in parts if p["type"] == "image_url"] == [images[i]]
        sizes.append(len(request["messages"][0]["content"].encode()))
        if scenario == "ax":
            assert fixture["tab_ids"](request)
        return steps[i] if i < 3 else 'done "verified"'

    with fixture["Replay"](reply) as rp, fixture["hub_session"](
        binary, hello=hello, owner=True, planner_url=rp.url
    ) as (ws, sock):
        seq = 7
        for index in range(-warmup, n):
            sent.clear()
            starts.clear()
            sizes.clear()
            arrivals, stamps = [], []
            queries = 0
            seq += 1
            fixture["frame"](ws, seq, frames[0])
            fixture["sync"](ws)
            t0 = now()
            task = fixture["control"](
                sock, "run_task", provider="openai:gpt-6-luna", max_turns=6, max_seconds=6,
                text=fixture["OPEN_TASK"] if browser else "依次完成三个步骤，看到结束标记后停止"
            )
            assert "value" in task
            while True:
                kind, data = fixture["nextmsg"](ws, t0 + 8)
                i = len(sent)
                if kind == "ax.query":
                    queries += 1
                    if data["kind"] == "native_windows":
                        fixture["send"](ws, "ax.result", query_id=data["query_id"], elements=[],
                                        frame=[800, 600], native_windows=[window])
                    elif not busy:
                        control = dict(fixture["BUTTON"], n=7+i, title=f"Step {i+1}", x=30 + 100*i)
                        fixture["send"](ws, "ax.result", query_id=data["query_id"], elements=[],
                                        frame=[800, 600], selected_window=window,
                                        native_table=dict(table=f"t{seq}", frame_seq=data["frame_seq"],
                                                          frame=[800, 600], elements=[control]))
                elif kind == "computer.commands":
                    arrivals.append(now())
                    assert len(data["cmds"]) == 1 and i < 3
                    c = data["cmds"][0]
                    assert c["line"] == steps[i] and c["mode"] == "background"
                    if browser and i:
                        assert c["browser_guard"] == ("fill" if i == 1 else "submit") and c["frame_seq"] == seq
                    if scenario == "ax":
                        assert c["element"] == {"table": f"t{seq}", "n": i + 7}
                    sent.append(c["cmd_id"])
                    fixture["send"](ws, "computer.command.results",
                                    results=[dict(cmd_id=c["cmd_id"], ok=True, feedback_after=now())])
                    seq += 1
                    stamps.append(now())
                    fixture["frame"](ws, seq, frames[i+1])
                elif kind == "task.updated" and data["state"] != "active":
                    end = now()
                    assert data["state"] == "done" and len(starts) == 4 and len(set(sent)) == 3
                    break
                elif kind in ("confirm.request", "error"):
                    raise AssertionError("意外的确认或错误")
            rp.calls.clear()
            rp.times.clear()
            if index >= 0:
                def ms(t):
                    return round(1000 * t, 4)
                yield dict(scenario=scenario, run=index + 1, first_command_ms=ms(arrivals[0] - t0),
                           gap_12_ms=ms(arrivals[1] - arrivals[0]), gap_23_ms=ms(arrivals[2] - arrivals[1]),
                           frame_1_request_ms=ms(starts[1] - stamps[0]), frame_2_request_ms=ms(starts[2] - stamps[1]),
                           frame_3_request_ms=ms(starts[3] - stamps[2]), task_ms=ms(end - t0),
                           ax_queries=queries, system_bytes=sum(sizes))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--hub", type=Path, default=ROOT / "cpp/build/ecu-hub")
    p.add_argument("--samples", type=int, default=30)
    p.add_argument("--warmup", type=int, default=3)
    p.add_argument("--csv", type=Path, required=True)
    p.add_argument("--scenarios", nargs="+", choices=SCENARIOS, default=SCENARIOS)
    args = p.parse_args()
    assert 0 < args.samples <= 500 and 0 <= args.warmup <= 20
    print("本机协议回放，无模型、无桌面。首动作、相邻动作、反馈帧到请求、三步总耗时（P50/P95 毫秒），平均 AX 查询数、提示字节")
    with args.csv.open("x", encoding="utf-8", newline="") as output:
        writer = None
        for scenario in args.scenarios:
            rows = list(run(args.hub.resolve(), scenario, args.samples, args.warmup))
            if writer is None:
                writer = csv.DictWriter(output, fieldnames=rows[0].keys())
                writer.writeheader()
            writer.writerows(rows)
            output.flush()

            def show(prefix):
                v = sorted(x for r in rows for k, x in r.items() if k.startswith(prefix))
                return f"{median(v):.2f}/{v[math.ceil(len(v)*.95)-1]:.2f}"

            print(scenario, len(rows), show("first_"), show("gap_"), show("frame_"), show("task_ms"),
                  round(sum(r["ax_queries"] for r in rows)/len(rows), 1),
                  round(sum(r["system_bytes"] for r in rows)/len(rows)), flush=True)


if __name__ == "__main__":
    main()
