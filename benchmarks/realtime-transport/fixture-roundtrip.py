#!/usr/bin/env python3
"""Reproduce real ScreenCaptureKit and background clicks against ECU's disposable AppKit fixture."""
import argparse
from contextlib import ExitStack
import csv
import json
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

    def wait(self, matches, timeout=12):
        end = monotonic() + timeout
        while monotonic() < end:
            try:
                stamp, line = self.events.get(timeout=max(.001, end - monotonic()))
            except Empty:
                break
            result = matches(line)
            if result is not None:
                return stamp, result
        raise RuntimeError("Fixture process did not reach the expected state. Last lines: "
                           + repr(self.lines[-12:]))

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


def object_from_line(line):
    if line.startswith("{"):
        return json.loads(line)
    return {}


class VideoFrames:
    def __init__(self, process):
        self.process = process
        self.content = {}
        self.decoded = set()
        self.last = 0

    def observe(self, line, after):
        value = object_from_line(line)
        kind = value.get("type")
        seq = value.get("frame")
        if kind == "frame":
            self.content[seq] = value["content"]
        elif kind == "decoded":
            self.decoded.add(seq)
        while len(self.content) > 64:
            self.content.pop(min(self.content))
        if len(self.decoded) > 64:
            self.decoded.remove(min(self.decoded))
        if seq in self.content and seq in self.decoded and seq > after:
            self.last = max(self.last, seq)
            return seq, self.content[seq]

    def next(self, after=0):
        return self.process.wait(lambda line: self.observe(line, after))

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
        raise RuntimeError(f"{Path(args[0]).name} returned {result.returncode}: {result.stderr.strip()}")
    return result.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--csv", type=Path, required=True)
    parser.add_argument("--samples", type=int, default=20, choices=range(1, 31), metavar="1..30")
    parser.add_argument("--button", choices=("standard", "custom"), default="custom")
    parser.add_argument("--client", type=Path, default=ROOT / "app/.build/webrtc/debug/ecu-client")
    parser.add_argument("--hub", type=Path, default=ROOT / "cpp/build/ecu-hub")
    args = parser.parse_args()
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
        key = secrets.token_hex(32)
        env = dict(PATH="/usr/bin:/bin", HOME=tmp, CFFIXED_USER_HOME=tmp, EX_C_USE_OWNER_TOKEN=key)
        target = Process(stack, [binary], env)
        target.wait(lambda line: line if line.startswith("windows normal=") else None)
        pid = str(target.proc.pid)
        located = required([client, "locate", "--app", bundle_id, "--id", args.button, "--in-app-frame"]).strip()
        if not re.fullmatch(r"\d+ \d+", located):
            raise RuntimeError("Cannot locate the fixture's own test button")
        x, y = map(int, located.split())
        brain = Process(stack, [hub, "serve", "--port", "0", "--socket", f"{tmp}/hub.sock",
                                "--app-provider", "fake:demo"], env)
        _, url = brain.wait(lambda line: re.search(r"ws://127\.0\.0\.1:\d+/v1/session", line))
        rx = Process(stack, [client, "video-receive"], env)
        _, offer = rx.wait(lambda line: line if line.startswith("http://127.0.0.1:") else None)
        tx = Process(stack, [client, "connect", "--brain", url[0], "--capture", "app", "--target-app", pid,
                             "--overlay", "--realtime-peer", offer, "--realtime-control"], env)
        _, dimensions = tx.wait(lambda line: re.search(r"frame seq=\d+ (\d+)x(\d+)", line))
        width, height = map(int, dimensions.groups())
        _, ready = rx.wait(lambda line: value if (value := object_from_line(line)).get("type") == "ready" else None)
        assert ready["control"] is True
        epoch = ready["session_epoch"]
        video = VideoFrames(rx)
        rows = []
        try:
            for index in range(1, args.samples + 4):
                if target.proc.poll() is not None:
                    raise RuntimeError("The isolated fixture was closed")
                _, (seq, content) = video.next(video.last)
                left, top, view_width, view_height = content
                point = dict(x=left + (x + .5) * view_width / width, y=top + (y + .5) * view_height / height)
                started = monotonic_ns()
                rx.send(dict(type="action", session_epoch=epoch, id=index, frame=seq,
                             steps=[dict(kind="click", points=[point])]))
                occurred, _ = target.wait(lambda line: line if line.startswith(f"ACK {args.button} ") else None)
                returned, reply = video.result(index)
                if reply["ok"] is not True:
                    raise RuntimeError(f"Fixture acknowledged but ECU reported {reply['status']}")
                if index > 3:
                    rows.append((index - 3, seq, (occurred - started) / 1e6, (returned - started) / 1e6))
            rx.send(dict(type="stop", session_epoch=epoch))
            tx.wait(lambda line: line if line.endswith("realtime video stopped") else None)
        except RuntimeError as failure:
            raise RuntimeError(f"{failure}\nClient: {tx.lines[-24:]}\nHub: {brain.lines[-8:]}\n"
                               f"Fixture: {target.lines[-8:]}") from None
    with args.csv.open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["sample", "frame", "send_to_fixture_ack_ms", "send_to_ecu_result_ms"])
        writer.writerows(rows)
    print(f"{len(rows)} background actions on {args.button} acknowledged by the isolated AppKit fixture.")


if __name__ == "__main__":
    main()
