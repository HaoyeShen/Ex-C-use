"""对比两个 ECU 构建的真实 MCP 和回环 WebSocket 路径，不使用桌面或模型。"""
import argparse
import csv
import math
from pathlib import Path
import statistics
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "app/scripts"))
from ecu_test_bridge import frame, mcp_session, receive, send


def run(binary, conditional, samples):
    with mcp_session(binary) as (ws, gateway):
        seq = 7
        for i in range(samples + 3):
            start = time.perf_counter()
            req = gateway.start("step", lines=["move 14 22"], expected_seq=seq, after_ms=240)
            cmd, = receive(ws, "computer.commands")["cmds"]
            first = time.perf_counter()
            send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
            receive(ws, "media.frame.refresh", reject=("computer.commands",))
            refresh = time.perf_counter()
            seq += 1
            frame(ws, seq, f"feedback-{seq}".encode())
            answer = gateway.finish(req)
            returned = time.perf_counter()
            assert answer["fresh_frame"] and answer["changed"] and answer["seq"] == seq

            req = gateway.start("step", lines=["move 15 22"], expected_seq=seq, after_ms=0)
            cmd, = receive(ws, "computer.commands")["cmds"]
            second = time.perf_counter()
            send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
            assert gateway.finish(req)["executed"]

            previous_seq = seq
            seq += 1
            start_observe = time.perf_counter()
            visible = threading.Timer(.030, frame, args=(ws, seq, f"state-{seq}".encode()))
            visible.start()
            if conditional:
                result = gateway.call("observe", if_seq=previous_seq, wait_ms=120)
            else:
                time.sleep(.120)
                result = gateway.call("observe", if_seq=previous_seq)
            elapsed_observe = time.perf_counter() - start_observe
            visible.join()
            assert not result["unchanged"] and result["seq"] == seq

            req = gateway.start("step", lines=["move 16 22"], expected_seq=seq, after_ms=240)
            cmd, = receive(ws, "computer.commands")["cmds"]
            natural_start = time.perf_counter()
            send(ws, "computer.command.results", results=[dict(cmd_id=cmd["cmd_id"], ok=True)])
            seq += 1
            stream = threading.Timer(.012, frame, args=(ws, seq, f"stream-{seq}".encode()))
            stream.start()
            natural = gateway.finish(req)
            natural_ms = (time.perf_counter() - natural_start) * 1000
            stream.join()
            assert natural["fresh_frame"] and natural["changed"] and natural["seq"] == seq

            if i >= 3:
                yield {
                    "first_dispatch": (first - start) * 1000,
                    "refresh_requested": (refresh - first) * 1000,
                    "feedback_returned": (returned - first) * 1000,
                    "dispatch_interval": (second - first) * 1000,
                    "observe_after_change": elapsed_observe * 1000,
                    "stream_frame_returned": natural_ms,
                }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--csv", type=Path, required=True)
    parser.add_argument("--samples-per-block", type=int, default=15)
    args = parser.parse_args()
    if args.samples_per_block < 1:
        parser.error("--samples-per-block 至少为 1")
    builds = {"baseline": args.baseline.resolve(), "candidate": args.candidate.resolve()}
    rows = []
    for block in range(4):
        order = ("baseline", "candidate") if block % 2 == 0 else ("candidate", "baseline")
        for build in order:
            for i, metrics in enumerate(run(builds[build], build == "candidate", args.samples_per_block)):
                rows.append(dict(build=build, block=block, sample=i, **metrics))
    with args.csv.open("x", newline="") as out:
        writer = csv.DictWriter(out, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    for metric in list(rows[0])[3:]:
        for build in builds:
            values = sorted(row[metric] for row in rows if row["build"] == build)
            print(f"{metric:22} {build:9} n={len(values):2} "
                  f"P50={statistics.median(values):7.3f} P95={values[math.ceil(.95 * len(values)) - 1]:7.3f} ms")


if __name__ == "__main__":
    main()
