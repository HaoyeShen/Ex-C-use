#!/usr/bin/env python3
"""Multi-step closed-loop benchmark & reproduction harness for Ex C-use (ECU).

Supports three clearly separated modes:
1. loopback: Isolated 3-step virtual canvas + real C++20 ecu-hub SafetyGate +
   WebRTC M159 H.264 encode/decode + LocalVideoReceiver + RealtimeVideoAgent.
2. live-window: Real AppKit `ControlFixture --multistep` window + ScreenCaptureKit +
   `ecu-client connect --realtime-control` + `ecu-client video-agent` (requires macOS TCC grants).
3. gpt-live-probe: Isolated single-canvas probe against OpenAI `/v1/live/sessions`
   WebRTC signaling + video track (`allowControl=False`, requires `OPENAI_API_KEY` in env).
"""
from __future__ import annotations

import argparse
import csv
import json
import math
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_CLIENT = ROOT / "app/.build/webrtc/debug/ecu-client"
DEFAULT_HUB = ROOT / "cpp/build/ecu-hub"
RESULTS_DIR = ROOT / "benchmarks/realtime-results"


def percentile(values: list[float], p: float) -> float | None:
    if not values:
        return None
    s = sorted(values)
    if len(s) == 1:
        return s[0]
    k = (len(s) - 1) * (p / 100.0)
    f = math.floor(k)
    c = math.ceil(k)
    if f == c:
        return s[int(k)]
    return s[f] * (c - k) + s[c] * (k - f)


def summarize(reports: list[dict], extra_first_visible: list[float] | None = None) -> dict:
    first_vis = extra_first_visible if extra_first_visible is not None else [
        r["submitToFirstVisibleMs"] for r in reports if r.get("submitToFirstVisibleMs") is not None
    ]
    gaps = [g for r in reports for g in r.get("adjacentActionGapsMs", [])]
    f2m = [s["frameToModelMs"] for r in reports for s in r.get("steps", [])]
    a2r = [s["actionToReceiptMs"] for r in reports for s in r.get("steps", [])]
    a2p = [
        s["actionToPostFrameMs"]
        for r in reports
        for s in r.get("steps", [])
        if s.get("actionToPostFrameMs") is not None
    ]
    totals = [r["taskTotalMs"] for r in reports if r.get("taskTotalMs") is not None]
    receipt_ok = sum(1 for r in reports if r.get("executorReceiptsAllOK") and r.get("actionsExecuted", 0) > 0)
    done_ok = sum(1 for r in reports if r.get("modelVerifiedDone"))
    succ = sum(1 for r in reports if r.get("taskSucceeded"))

    def stats(xs: list[float]) -> dict:
        return {
            "n": len(xs),
            "p50": round(percentile(xs, 50), 3) if xs else None,
            "p95": round(percentile(xs, 95), 3) if xs else None,
            "min": round(min(xs), 3) if xs else None,
            "max": round(max(xs), 3) if xs else None,
        }

    n = len(reports)
    return {
        "runs": n,
        "executor_receipts_ok": receipt_ok,
        "model_verified_done": done_ok,
        "task_succeeded": succ,
        "success_rate": round(succ / n, 4) if n else 0.0,
        "stale_rejections_total": sum(r.get("staleRejections", 0) for r in reports),
        "dropped_frames_total": sum(r.get("droppedVideoFrames", 0) for r in reports),
        "submit_to_first_visible_ms": stats(first_vis),
        "adjacent_action_gap_ms": stats(gaps),
        "frame_to_model_ms": stats(f2m),
        "action_to_receipt_ms": stats(a2r),
        "action_to_post_frame_ms": stats(a2p),
        "task_total_ms": stats(totals),
    }


def write_csvs(tag: str, reports: list[dict], source_kind: str) -> tuple[Path, Path]:
    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    runs_csv = RESULTS_DIR / f"multistep-{tag}-runs.csv"
    steps_csv = RESULTS_DIR / f"multistep-{tag}-steps.csv"
    with runs_csv.open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow([
            "source", "model", "sample", "actions_executed",
            "executor_receipts_all_ok", "model_verified_done", "task_succeeded",
            "stale_rejections", "dropped_video_frames",
            "submit_to_first_action_ms", "submit_to_first_visible_ms",
            "task_total_ms", "summary", "error",
        ])
        for i, r in enumerate(reports, 1):
            w.writerow([
                source_kind, r.get("model", ""), i, r.get("actionsExecuted", 0),
                r.get("executorReceiptsAllOK", False), r.get("modelVerifiedDone", False),
                r.get("taskSucceeded", False),
                r.get("staleRejections", 0), r.get("droppedVideoFrames", 0),
                r.get("submitToFirstActionMs", ""), r.get("submitToFirstVisibleMs", ""),
                r.get("taskTotalMs", ""), r.get("summary", ""), r.get("error", ""),
            ])
    with steps_csv.open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow([
            "source", "model", "sample", "step", "frame", "command",
            "x", "y", "frame_to_model_ms", "action_to_receipt_ms",
            "action_to_post_frame_ms", "executor_receipt_ok", "receipt_status",
        ])
        for i, r in enumerate(reports, 1):
            for s in r.get("steps", []):
                w.writerow([
                    source_kind, r.get("model", ""), i, s.get("step"), s.get("frame"),
                    s.get("command"), s.get("x"), s.get("y"), s.get("frameToModelMs"),
                    s.get("actionToReceiptMs"), s.get("actionToPostFrameMs", ""),
                    s.get("executorReceiptOK"), s.get("receiptStatus"),
                ])
    return runs_csv, steps_csv


def run_loopback(args: argparse.Namespace) -> int:
    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    raw_json = RESULTS_DIR / f"multistep-{args.tag}.json"
    cmd = [
        str(args.client), "video-loopback-e2e",
        "--model", args.model,
        "--samples", str(args.samples),
        "--min-actions", "3",
        "--max-steps", str(args.max_steps),
        "--report-json", str(raw_json),
    ]
    if args.coords:
        cmd += ["--coords", args.coords]
    if args.delay_ms > 0:
        cmd += ["--delay-ms", str(args.delay_ms)]
    if args.drop_every > 0:
        cmd += ["--drop-every", str(args.drop_every)]
    if args.bitrate_kbps > 0:
        cmd += ["--bitrate-kbps", str(args.bitrate_kbps)]
    if args.resize_stage is not None:
        cmd += ["--resize-stage", str(args.resize_stage)]
    if args.no_hub:
        cmd.append("--no-hub")
    else:
        cmd += ["--hub", str(args.hub)]

    proc = subprocess.run(cmd, cwd=str(ROOT), capture_output=False)
    if not raw_json.exists():
        print(f"missing report json {raw_json}", file=sys.stderr)
        return 1
    data = json.loads(raw_json.read_text())
    reports = data.get("reports", [])
    source = "loopback_no_hub" if args.no_hub else "loopback_with_cpp_hub"
    runs_csv, steps_csv = write_csvs(args.tag, reports, source)
    summary = summarize(reports)
    summary["source"] = source
    summary["model"] = args.model
    summary["runs_csv"] = str(runs_csv.relative_to(ROOT))
    summary["steps_csv"] = str(steps_csv.relative_to(ROOT))
    summary_path = RESULTS_DIR / f"multistep-{args.tag}-summary.json"
    summary_path.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n")
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0 if proc.returncode == 0 else 1


def compile_fixture(out_bin: Path) -> Path:
    src = ROOT / "app/TestSupport/ControlFixture.swift"
    subprocess.run(["swiftc", str(src), "-o", str(out_bin)], check=True)
    return out_bin


def run_live_window(args: argparse.Namespace) -> int:
    doc = subprocess.run([str(args.client), "doctor"], capture_output=True, text=True)
    print(doc.stdout, end="")
    if "MISS Screen Recording" in doc.stdout or "MISS Accessibility" in doc.stdout or "MISS Post events" in doc.stdout:
        print(
            "\nBLOCKED_TCC: 当前运行终端缺少 Screen Recording / Accessibility / Post events 权限。\n"
            "请在系统设置中授权并重启宿主终端，或在已授权终端中执行：\n"
            f"  python3 benchmarks/realtime-transport/multistep-model-e2e.py --mode live-window --model {args.model} --samples {args.samples} --tag {args.tag}",
            file=sys.stderr,
        )
        return 2

    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    reports: list[dict] = []
    first_visible_list: list[float] = []
    with TemporaryDirectory(prefix="ecu-live-", dir="/tmp") as tmp:
        tmp_dir = Path(tmp)
        fix_bin = compile_fixture(tmp_dir / "ControlFixture")

        for idx in range(1, args.samples + 1):
            owner_token = secrets.token_hex(32)
            sock = tmp_dir / f"c-{idx}.sock"
            rep_json = tmp_dir / f"agent-{idx}.json"
            fix = subprocess.Popen(
                [str(fix_bin), "--multistep"],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
                text=True,
            )
            hub = None
            agent = None
            conn = None
            try:
                ready_line = fix.stderr.readline()
                if "multistep=1" not in ready_line:
                    raise RuntimeError(f"ControlFixture failed to launch: {ready_line}")
                m = re.search(r"time=([0-9.]+)", ready_line)
                fix_start_wall = float(m.group(1)) if m else time.time()

                hub_env = dict(HOME=str(tmp_dir), PATH="/usr/bin:/bin", EX_C_USE_OWNER_TOKEN=owner_token)
                hub = subprocess.Popen(
                    [str(args.hub), "serve", "--port", "0", "--socket", str(sock), "--app-provider", "fake:demo"],
                    stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, env=hub_env, text=True,
                )
                hub_line = hub.stderr.readline()
                ws_m = re.search(r"ws://127\.0\.0\.1:\d+/v1/session", hub_line)
                if not ws_m:
                    raise RuntimeError(f"ecu-hub failed to listen: {hub_line}")
                ws_url = ws_m.group(0)

                agent_cmd = [
                    str(args.client), "video-agent",
                    "--model", args.model,
                    "--min-actions", "3",
                    "--max-steps", str(args.max_steps),
                    "--report-json", str(rep_json),
                ]
                if args.coords:
                    agent_cmd += ["--coords", args.coords]
                agent = subprocess.Popen(
                    agent_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=os.environ.copy()
                )
                peer_url = agent.stdout.readline().strip()
                if not peer_url.startswith("http://127.0.0.1:"):
                    raise RuntimeError(f"video-agent failed to listen: {peer_url}")

                submit_wall = time.time()
                conn_env = os.environ.copy()
                conn_env["EX_C_USE_OWNER_TOKEN"] = owner_token
                conn = subprocess.Popen(
                    [
                        str(args.client), "connect",
                        "--brain", ws_url,
                        "--mode", "background",
                        "--capture", "app",
                        "--target-app", "ControlFixture",
                        "--confirmations", "off",
                        "--overlay",
                        "--realtime-peer", peer_url,
                        "--realtime-control",
                        "--fps", "30",
                    ],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=conn_env,
                )
                agent.wait(timeout=90)
                fix_done_wall = None
                fix_step1_wall = None
                if fix.poll() is None:
                    fix.terminate()
                for line in fix.stderr.read().splitlines():
                    if "FIXTURE_STEP step=1" in line and fix_step1_wall is None:
                        tm = re.search(r"time=([0-9.]+)", line)
                        if tm:
                            fix_step1_wall = float(tm.group(1))
                    if "FIXTURE_DONE" in line:
                        tm = re.search(r"time=([0-9.]+)", line)
                        if tm:
                            fix_done_wall = float(tm.group(1))
                r = json.loads(rep_json.read_text()) if rep_json.exists() else {"taskSucceeded": False}
                r["fixtureVerifiedDone"] = fix_done_wall is not None
                if fix_step1_wall is not None:
                    fv = (fix_step1_wall - submit_wall) * 1000.0
                    first_visible_list.append(fv)
                    r["submitToFirstVisibleMs"] = fv
                reports.append(r)
            finally:
                for p in (conn, agent, hub, fix):
                    if p is not None and p.poll() is None:
                        p.terminate()
                        try:
                            p.wait(timeout=2)
                        except subprocess.TimeoutExpired:
                            p.kill()

    runs_csv, steps_csv = write_csvs(args.tag, reports, "live_appkit_window")
    summary = summarize(reports, first_visible_list if first_visible_list else None)
    summary["source"] = "live_appkit_window"
    summary["model"] = args.model
    summary["fixture_done_count"] = sum(1 for r in reports if r.get("fixtureVerifiedDone"))
    summary["runs_csv"] = str(runs_csv.relative_to(ROOT))
    summary["steps_csv"] = str(steps_csv.relative_to(ROOT))
    (RESULTS_DIR / f"multistep-{args.tag}-summary.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n")
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0 if summary["task_succeeded"] == len(reports) and reports else 1


def run_gpt_live_probe(args: argparse.Namespace) -> int:
    if not os.environ.get("OPENAI_API_KEY"):
        print("缺少 OPENAI_API_KEY 环境变量（不读取或绕过未授权钥匙串弹窗）", file=sys.stderr)
        return 2
    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    out = RESULTS_DIR / f"gpt-live-probe-{args.tag}.json"
    proc = subprocess.run(
        [str(args.client), "gpt-live-probe", "--duration", str(args.duration), "--report-json", str(out)],
        cwd=str(ROOT),
    )
    return proc.returncode


def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--mode", choices=["loopback", "live-window", "gpt-live-probe"], default="loopback")
    p.add_argument("--model", default="ollama:gemma4:12b")
    p.add_argument("--samples", type=int, default=5)
    p.add_argument("--max-steps", type=int, default=10)
    p.add_argument("--coords", choices=["pixels", "normalized1000"], default=None)
    p.add_argument("--delay-ms", type=int, default=0)
    p.add_argument("--drop-every", type=int, default=0)
    p.add_argument("--bitrate-kbps", type=int, default=0)
    p.add_argument("--resize-stage", type=int, default=None)
    p.add_argument("--no-hub", action="store_true")
    p.add_argument("--duration", type=float, default=5.0)
    p.add_argument("--tag", default="run")
    p.add_argument("--client", type=Path, default=DEFAULT_CLIENT)
    p.add_argument("--hub", type=Path, default=DEFAULT_HUB)
    args = p.parse_args()
    if args.mode == "loopback":
        return run_loopback(args)
    if args.mode == "live-window":
        return run_live_window(args)
    return run_gpt_live_probe(args)


if __name__ == "__main__":
    raise SystemExit(main())
