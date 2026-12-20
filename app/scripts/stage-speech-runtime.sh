#!/bin/bash
# Stage only model-independent data. The runtime itself is statically linked.
set -euo pipefail
CONTENTS="$1"
SPEECH="$CONTENTS/Resources/Speech"
ROOT="$(cd "$(dirname "$0")"/../.. && pwd)"
VENDOR="$ROOT/cpp/vendor"
mkdir -p "$SPEECH"
cp "$ROOT/app/Resources/Speech/"*.onnx "$ROOT/app/Resources/Speech/"*.txt "$SPEECH/"
cp "$VENDOR/onnxruntime/LICENSE" "$SPEECH/onnxruntime-LICENSE.txt"
cp "$VENDOR/onnxruntime/ThirdPartyNotices.txt" "$SPEECH/"
cp "$VENDOR/tomlplusplus/LICENSE" "$CONTENTS/Resources/tomlplusplus-LICENSE.txt"
