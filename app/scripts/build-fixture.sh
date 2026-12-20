#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
swift build -c debug --product FixtureApp -j 4
target=build/FixtureApp.app
mkdir -p "$target/Contents/MacOS"
cp Resources/FixtureApp-Info.plist "$target/Contents/Info.plist"
cp .build/debug/FixtureApp "$target/Contents/MacOS/FixtureApp"
/usr/bin/codesign --force --sign - "$target"
/usr/bin/codesign --verify --deep --strict "$target"
