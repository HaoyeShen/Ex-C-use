#!/bin/bash
# Run the product's native signaling, H.264 and DataChannel fixture without a screen or API key.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd -P)"
out="${1:-${TMPDIR:-/tmp}/ecu-product-loopback}"
mkdir -p "$out"
EX_C_USE_WEBRTC=1 ECU_RTC_RUN_BENCHMARK=1 "$root/app/scripts/test.sh" \
    --scratch-path .build/webrtc --filter testHTTPVideoFrameToActionAndRevocation -j "${JOBS:-6}" \
    2>&1 | tee "$out/run.log"
awk 'BEGIN { print "frame,render_to_decode_ms" }
    /^ECU_RTC_FRAME,/ { sub(/^ECU_RTC_FRAME,/, ""); print }' "$out/run.log" > "$out/frames.csv"
awk 'BEGIN { print "id,frame,send_to_mapped_action_ms,send_to_mock_receipt_ms" }
    /^ECU_RTC_CONTROL,/ { sub(/^ECU_RTC_CONTROL,/, ""); print }' "$out/run.log" > "$out/control.csv"
python3 -I -B - "$out" <<'PY'
import csv
import math
from pathlib import Path
import statistics
import sys

folder = Path(sys.argv[1])
for name, column in (("frames", "render_to_decode_ms"), ("control", "send_to_mapped_action_ms"),
                     ("control", "send_to_mock_receipt_ms")):
    with (folder / (name + ".csv")).open() as file:
        samples = sorted(float(row[column]) for row in csv.DictReader(file))
    if not samples:
        raise SystemExit("No samples for " + column)
    p95 = samples[math.ceil(len(samples) * 0.95) - 1]
    print(f"{column}: n={len(samples)}, P50={statistics.median(samples):.3f} ms, P95={p95:.3f} ms")
PY
