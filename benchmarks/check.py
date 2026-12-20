"""Calculate the comparison from local test observations. No application access needed."""
import math
import csv
from pathlib import Path
from statistics import median

def rows(name):
    with (Path(__file__).parent/(name+".csv")).open(newline="",encoding="utf-8") as f:
        return list(csv.DictReader(f))

def summary(seq):
    samples=sorted(map(float,seq))
    return (len(samples),round(median(samples),2),round(samples[math.ceil(len(samples)*.95)-1],2))

print("Milliseconds, columns are count / median / P95")
medians=[]
for build in ("0.3.0","1.0"):
    data=[r for r in rows("feedback") if r["build"]==build]
    assert len(data)==60
    print(build, "first correct",sum(int(r["first_correct"]) for r in data),"/",len(data))
    for field in ("action_ms","first_response_ms","verified_frame_ms"):
        m=summary(r[field] for r in data)
        print(field,*m)
        if field=="verified_frame_ms":medians.append(m[1])
    targets=[r for r in rows("buttons-ab") if r["build"]==build]
    print("observed",sum(int(r["observed"]) for r in targets),"/ 100")
    print("disabled blocked",sum(int(r["disabled_refused"]) for r in targets),"/ 20")
print("Median verified frame reduction",round(100*(1-medians[1]/medians[0]),1),"%")
for hz in ("60","120"):
    data=[r for r in rows("key-intervals") if r["rate_hz"]==hz]
    print(hz,"Hz",*summary(r["os_interval_ms"] for r in data))
    print(hz,"Hz first key",*summary(r["first_key_ms"] for r in rows("key-starts") if r["rate_hz"]==hz))
data=rows("buttons-mcp")
assert len(data)==sum(int(r["correct"]) for r in data)==60
print("MCP mixed buttons", *summary(r["frame_ms"] for r in data))
data=rows("mixed-controls")
for field in ("moves","ticks","missed","held"):
    print(field,sum(int(r[field]) for r in data))

print("Game mode comparison, including the first gesture")
drags = rows("drag-1.1")
for ver, mode, hz in [("1.0","on","0"), ("1.1","on","0"), ("1.1","on","60"),
                      ("1.1","on","120"), ("1.1","off","0")]:
    data = [r for r in drags if (r["build"],r["mode"],r["drag_hz"]) == (ver,mode,hz)]
    assert data and all(int(r["endpoint_ok"]) == 1 and int(r["move_events"]) > 0 for r in data)
    print(ver,mode,hz, "received",*summary(r["up_received_ms"] for r in data),
          "ack",*summary(r["acknowledgement_ms"] for r in data),
          "first", round(float(data[0]["up_received_ms"]),2),
          "both ticks",sum(int(r["both_sampled"]) for r in data))
buttons = rows("buttons-1.1")
print("1.1 button matches",sum(int(r["correct"]) for r in buttons),
      "action",*summary(r["action_ms"] for r in buttons),
      "feedback",*summary(r["frame_ms"] for r in buttons))
keys = rows("keys-1.1")
print("1.1 single key",*summary(r["single_ms"] for r in keys))
for fps in ("60","120"):
    timed = [r for r in rows("sequence-1.1") if r["fps"] == fps]
    print("1.1",fps,"Hz",*summary(r["os_interval_ms"] for r in timed),
          "input pairs",len(timed) + len({r["round"] for r in timed}))


startup_file = Path(__file__).parent / "startup-1.1.1.csv"
feedback_file = Path(__file__).parent / "capture-1.1.1.csv"
gate_file = Path(__file__).parent / "frame-gate-1.1.1.csv"
if startup_file.exists() and feedback_file.exists() and gate_file.exists():
    for build in ("1.1", "1.1.1"):
        startup = [r for r in rows("startup-1.1.1") if r["build"] == build]
        data = [r for r in rows("capture-1.1.1") if r["build"] == build]
        print(build, "local service startup", *summary(r["ensure_ms"] for r in startup),
              "first", startup[0]["ensure_ms"], "ready", sum(int(r["ready"]) for r in startup), "/", len(startup))
        for field in ("target_ms", "return_ms", "verified_ms", "first_observe_ms"):
            print(field, *summary(r[field] for r in data if r[field]))
        first = [r for r in data if r["index"] == "0"]
        print("first click return", *summary(r["return_ms"] for r in first))
        print("first image correct", sum(int(r["correct"]) for r in data), "/", len(data),
              "verified after observe", sum(int(r["verified"]) for r in data), "/", len(data))
        gates = [r for r in rows("frame-gate-1.1.1") if r["build"] == build]
        for width in ("668", "1280"):
            sized = [r for r in gates if r["width"] == width]
            print("gate", width, "µs", *[round(median(float(r[k]) for r in sized), 2)
                                          for k in ("first_us", "median_us", "p95_us")])
