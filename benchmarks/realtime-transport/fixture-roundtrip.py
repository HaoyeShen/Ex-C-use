#!/usr/bin/env python3
"""Reproduce real ScreenCaptureKit and background clicks against ECU's disposable AppKit fixture."""
import argparse
from contextlib import ExitStack
import csv
import json
import math
import os
from pathlib import Path
import plistlib
from queue import Empty, Queue
import re
import secrets
import subprocess
import tempfile
from threading import Thread
from time import monotonic, monotonic_ns
from uuid import uuid4


ROOT = Path(__file__).resolve().parents[2]


class Process:
    def __init__(self, stack, args, env):
        self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, env=env, text=True, bufsize=1)
        self.events = Queue()
        self.lines = []
        stack.callback(self.close)
        for pipe in (self.proc.stdout, self.proc.stderr):
            Thread(target=self.read, args=(pipe,), daemon=True).start()

    def read(self, pipe):
        for line in pipe:
            line = line.rstrip()
            self.lines.append(line)
            self.events.put((monotonic_ns(), line))
        if pipe == self.proc.stdout:
            self.events.put((monotonic_ns(), None))

    def wait(self, matches, timeout=12):
        end = monotonic() + timeout
        while monotonic() < end:
            try:
                stamp, line = self.events.get(timeout=max(.001, end - monotonic()))
            except Empty:
                break
            if line is None:
                raise RuntimeError("A test channel closed")
            result = matches(line)
            if result is not None:
                return stamp, result
        raise RuntimeError("Fixture process did not reach the expected state")

    def send(self, event):
        self.proc.stdin.write(json.dumps(event) + "\n")
        self.proc.stdin.flush()

    def close(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=4)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        for pipe in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
            pipe.close()


def termination_hint(tx, *, timeout=.35):
    # The publisher closes the peer before its main queue reports why.
    # Wait only on the failure path. Never echo a channel line, URL, or input.
    def reason(line):
        if "realtime manual takeover:" in line:
            return "manual"
        match = re.search(r"realtime video ended: (user|privacy|target|capture|transport)$", line)
        return match.group(1) if match else None

    for line in reversed(tx.lines):
        hint = reason(line)
        if hint is not None:
            return hint
    try:
        return tx.wait(reason, timeout=timeout)[1]
    except RuntimeError:
        return "unknown"


def object_from_line(line):
    if line.startswith("{"):
        return json.loads(line)
    return {}


def source_time(value):
    if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
        raise RuntimeError("Missing or invalid capture boundary")
    return value


class VideoFrames:
    def __init__(self, process, epoch):
        self.process = process
        self.epoch = epoch
        self.content = {}
        self.decoded = {}

    def observe(self, line, after, captured_after=None):
        value = object_from_line(line)
        kind = value.get("type")
        seq = value.get("frame")
        if kind in ("frame", "result") and value.get("session_epoch") != self.epoch:
            raise RuntimeError("Session changed while measuring feedback")
        if kind == "frame":
            self.content[seq] = (value["content"], source_time(value.get("captured_at")))
        elif kind == "decoded":
            self.decoded[seq] = value.get("lamp")
        while len(self.content) > 64:
            self.content.pop(min(self.content))
        if len(self.decoded) > 64:
            self.decoded.pop(min(self.decoded))
        if seq in self.content and seq in self.decoded and seq > after:
            content, captured = self.content[seq]
            if captured_after is None or captured > captured_after:
                return seq, content

    def next(self, after=0, captured_after=None):
        return self.process.wait(lambda line: self.observe(line, after, captured_after))

    def wait_lamp(self, expected, first, boundary=None):
        stamp, (seq, content) = first
        end = monotonic() + 6
        while self.decoded.get(seq) != expected:
            if monotonic() >= end:
                raise RuntimeError("No fresh frame confirmed the expected fixture indicator")
            stamp, (seq, content) = self.next(seq, boundary)
        return stamp, (seq, content)

    def visible_candidates(self, first, expected, boundary, started, windows):
        # Evaluate all candidate cut-offs against ONE stream and ONE click.
        # No extra input, frames, screenshots or model calls are requested.
        stamp, (seq, content) = first
        candidates = []
        visible = None
        end = monotonic() + 6
        while True:
            delay = (self.content[seq][1] - boundary) * 1000
            lit = self.decoded.get(seq) == expected
            ms = (stamp - started) / 1e6
            if lit and visible is None:
                visible = ms
            while len(candidates) < len(windows) and delay > windows[len(candidates)]:
                candidates.append((ms, int(lit)))
            if lit and len(candidates) == len(windows):
                return seq, content, (visible, *(x for pair in candidates for x in pair))
            if monotonic() >= end:
                raise RuntimeError("No suitable post-action frame for the timing sweep")
            stamp, (seq, content) = self.next(seq, boundary)

    def result(self, id_):
        def matching(line):
            self.observe(line, 0)
            value = object_from_line(line)
            if value.get("type") == "result" and value.get("id") == id_:
                return value
        return self.process.wait(matching)


def required(args):
    result = subprocess.run(args, capture_output=True, timeout=30, text=True)
    if result.returncode != 0:
        raise RuntimeError(f"{Path(args[0]).name} returned {result.returncode}")
    return result.stdout


def compile_receiver(tmp, build):
    # Reuse the SwiftPM graph from the local WebRTC build, but keep this
    # fixture-only indicator detector outside the application and its CLI.
    modules = {"ArchiveCore.build", "ArchiveClient.build", "ECUNative.build", "ECUWebRTC.build"}
    link = build / "ecu-client.product" / "Objects.LinkFileList"
    if not link.is_file():
        raise RuntimeError("Build the WebRTC ecu-client first, or pass --swift-bin")
    objects = [Path(line) for line in link.read_text().splitlines() if Path(line).parent.name in modules]
    if {p.parent.name for p in objects} != modules or not all(p.is_file() for p in objects):
        raise RuntimeError("Incomplete WebRTC object list")
    dest = Path(tmp) / "FixtureReceiver"
    command = ["/usr/bin/xcrun", "swiftc", "-swift-version", "5", "-O",
               "-I", build / "Modules", "-I", build / "ECUNative.build", "-I", build / "ECUWebRTC.build",
               "-F", build, "-Xlinker", "-rpath", "-Xlinker", build, *objects,
               Path(__file__).with_name("FixtureReceiver.swift"), "-lc++"]
    for framework in ("WebRTC CoreVideo Carbon Security ScreenCaptureKit AVFoundation Speech "
                      "ApplicationServices AppKit AudioToolbox ServiceManagement CoreAudio").split():
        command.extend(["-framework", framework])
    required([*command, "-o", dest])
    return str(dest)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--csv", type=Path, required=True)
    parser.add_argument("--samples", type=int, default=20, choices=range(1, 31), metavar="1..30")
    parser.add_argument("--button", choices=("standard", "custom"), default="custom")
    parser.add_argument("--client", type=Path, default=ROOT / "app/.build/webrtc/debug/ecu-client")
    parser.add_argument("--hub", type=Path, default=ROOT / "cpp/build/ecu-hub")
    parser.add_argument("--verify-indicator", action="store_true",
                        help="Time the first fresh decoded frame showing the expected indicator change")
    parser.add_argument("--swift-bin", type=Path, default=ROOT / "app/.build/webrtc-release/release",
                        help="Local WebRTC SwiftPM binary directory, only for --verify-indicator")
    parser.add_argument("--sample-frame-timing", action="store_true",
                        help="Compare the first decoded result at several source time cut-offs for each click")
    args = parser.parse_args()
    if args.sample_frame_timing and not args.verify_indicator:
        parser.error("--sample-frame-timing requires --verify-indicator")
    windows = [0, 4, 8, 12, 16, 20, 24, 32] if args.sample_frame_timing else []
    client, hub = map(lambda path: str(path.resolve()), (args.client, args.hub))
    report = required([client, "doctor"])
    if not all(f"ok   {permission}" in report for permission in ("Screen Recording", "Accessibility", "Listen to input")):
        raise SystemExit("The test runner needs existing Screen Recording, Accessibility and Input Monitoring.")
    with tempfile.TemporaryDirectory(prefix="ecu-fixture-", dir="/tmp") as tmp, ExitStack() as stack:
        fixture = Path(tmp) / "ECUControlFixture.app"
        binary = fixture / "Contents/MacOS/ECUControlFixture"
        binary.parent.mkdir(parents=True)
        bundle_id = "local.ecu.fixture." + uuid4().hex
        (fixture / "Contents/Info.plist").write_bytes(plistlib.dumps({
            "CFBundleExecutable": binary.name, "CFBundleIdentifier": bundle_id,
            "CFBundleName": binary.name, "CFBundlePackageType": "APPL", "LSUIElement": True,
        }))
        required(["/usr/bin/swiftc", "-O", str(ROOT / "app/TestSupport/ControlFixture.swift"), "-o", binary])
        rx_command = ([compile_receiver(tmp, args.swift_bin.resolve())] if args.verify_indicator
                      else [client, "video-receive"])
        key = secrets.token_hex(32)
        env = dict(PATH="/usr/bin:/bin", HOME=tmp, CFFIXED_USER_HOME=tmp, EX_C_USE_OWNER_TOKEN=key)
        target = Process(stack, [binary, "--check-background"], env)
        target.wait(lambda line: line if line.startswith("windows normal=") else None)
        pid = str(target.proc.pid)
        located = required([client, "locate", "--app", bundle_id, "--id", args.button, "--in-app-frame"]).strip()
        if not re.fullmatch(r"\d+ \d+", located):
            raise RuntimeError("Cannot locate the fixture's own test button")
        x, y = map(int, located.split())
        brain = Process(stack, [hub, "serve", "--port", "0", "--socket", f"{tmp}/hub.sock",
                                "--app-provider", "fake:demo"], env)
        _, url = brain.wait(lambda line: re.search(r"ws://127\.0\.0\.1:\d+/v1/session", line))
        rx = Process(stack, rx_command, env)
        _, offer = rx.wait(lambda line: line if line.startswith("http://127.0.0.1:") else None)
        tx = Process(stack, [client, "connect", "--brain", url[0], "--capture", "app", "--target-app", pid,
                             "--overlay", "--realtime-peer", offer, "--realtime-control"], env)
        _, dimensions = tx.wait(lambda line: re.search(r"frame seq=\d+ (\d+)x(\d+)", line))
        width, height = map(int, dimensions.groups())
        _, ready = rx.wait(lambda line: value if (value := object_from_line(line)).get("type") == "ready" else None)
        assert ready["control"] is True
        epoch = ready["session_epoch"]
        video = VideoFrames(rx, epoch)
        rows = []
        stage = "initial frame"
        try:
            initial = video.next()
            if args.verify_indicator:
                initial = video.wait_lamp("indigo", initial)
            _, (seq, content) = initial
            for index in range(1, args.samples + 4):
                if target.proc.poll() is not None:
                    raise RuntimeError("The isolated fixture was closed")
                left, top, view_width, view_height = content
                point = dict(x=left + (x + .5) * view_width / width, y=top + (y + .5) * view_height / height)
                started = monotonic_ns()
                rx.send(dict(type="action", session_epoch=epoch, id=index, frame=seq,
                             steps=[dict(kind="click", points=[point])]))
                stage = "execution receipt"
                returned, reply = video.result(index)
                if reply["ok"] is not True:
                    status = reply.get("status", "")
                    reason = status if status in {"stale_frame", "stale_target", "interrupted", "video_revoked",
                                                  "invalid_action", "stopped", "failed"} else "rejected"
                    raise RuntimeError(f"Input refused ({reason})")
                stage = "AppKit acknowledgment"
                occurred, _ = target.wait(lambda line: line if line.startswith(f"ACK {args.button} ") else None)
                stage = "new frame"
                # A decoded image could have been *captured* before the click.
                # Match its watermark and check both times on the publisher's clock.
                boundary = source_time(reply.get("capture_after"))
                first = video.next(seq, boundary)
                post, (new_seq, content) = first
                visible = ()
                if args.verify_indicator:
                    stage = "visible response"
                    expected = "green" if index % 2 else "indigo"
                    if windows:
                        new_seq, content, visible = video.visible_candidates(first, expected, boundary, started, windows)
                    else:
                        lit, (new_seq, content) = video.wait_lamp(expected, first, boundary)
                        visible = ((lit - started) / 1e6,)
                if index > 3:
                    rows.append((index - 3, seq, (occurred - started) / 1e6,
                                 (returned - started) / 1e6, (post - started) / 1e6, *visible))
                seq = new_seq
            stage = "shutdown"
            rx.send(dict(type="stop", session_epoch=epoch))
            tx.wait(lambda line: line if line.endswith("realtime video stopped") else None)
            if "UNEXPECTED_FOCUS" in target.lines:
                raise RuntimeError("Fixture became active during a background task")
            events = [s for s in target.lines if s.startswith("ACK ")]
            if len(events) != args.samples + 3 or not all(s.startswith(f"ACK {args.button} ") for s in events):
                raise RuntimeError("Unexpected click count or incorrect target")
            if not all(r[2] > 0 and r[3] > 0 and r[4] > 0 for r in rows):
                raise RuntimeError("Observed an event from before input")
        except (RuntimeError, BrokenPipeError) as failure:
            hint = termination_hint(tx)
            count = sum(s.startswith("ACK ") for s in target.lines)
            if hint == "manual":
                raise RuntimeError(f"Manual takeover at {stage}, {len(rows)} samples and {count} clicks") from None
            states = [proc.proc.poll() for proc in (tx, rx, brain, target)]
            raise RuntimeError(f"Stopped at {stage} after {len(rows)} samples and {count} clicks, "
                               f"publisher={hint}, client/receiver/Hub/fixture status {states}: {failure}") from None
    with args.csv.open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["sample", "frame", "send_to_fixture_ack_ms", "send_to_ecu_result_ms",
                         "send_to_post_frame_ms"] +
                        (["send_to_visible_ms"] if args.verify_indicator else []) +
                        [field for ms in windows for field in (f"cut_{ms}_time_ms", f"cut_{ms}_visible")])
        writer.writerows(rows)
    print(f"{len(rows)} background actions on {args.button} confirmed once each without activating the fixture.")


if __name__ == "__main__":
    main()
