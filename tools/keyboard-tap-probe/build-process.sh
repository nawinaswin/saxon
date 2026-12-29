#!/bin/sh
set -eu

REPO_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BUILD_DIR="$REPO_ROOT/build/keyboard-event-process"
EXECUTABLE="$BUILD_DIR/SaxonKeyboardEventProcess"
SOURCE="$REPO_ROOT/tools/keyboard-tap-probe/keyboard_tap_probe.swift"
CODE_ID="com.saxon.keyboard-event-process"

mkdir -p "$BUILD_DIR"
xcrun swiftc -O -D KEYBOARD_EVENT_PROCESS \
  -target "$(uname -m)-apple-macos15.0" \
  -module-cache-path "$BUILD_DIR/ModuleCache" \
  -framework ApplicationServices -framework CoreGraphics \
  "$SOURCE" -o "$EXECUTABLE"

codesign --force --sign - \
  --identifier "$CODE_ID" \
  --requirements "=designated => identifier \"$CODE_ID\"" \
  "$EXECUTABLE"
codesign --verify --strict "$EXECUTABLE"

echo "Built standalone process: $EXECUTABLE"
echo "Code identity: $CODE_ID"
echo "Run in the foreground: \"$EXECUTABLE\""
