#!/bin/sh
set -eu

REPO_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BUILD_DIR="$REPO_ROOT/build/keyboard-tap-probe"
APP_BUNDLE="$BUILD_DIR/Saxon Keyboard Tap Probe.app"
APP_CONTENTS="$APP_BUNDLE/Contents"
APP_EXECUTABLE="$APP_CONTENTS/MacOS/KeyboardTapProbe"
SOURCE="$REPO_ROOT/tools/keyboard-tap-probe/keyboard_tap_probe.swift"

mkdir -p "$APP_CONTENTS/MacOS"
xcrun swiftc -O -target "$(uname -m)-apple-macos15.0" \
  -module-cache-path "$BUILD_DIR/ModuleCache" \
  -framework ApplicationServices -framework CoreGraphics \
  "$SOURCE" -o "$APP_EXECUTABLE"
python3 - "$APP_CONTENTS/Info.plist" <<'PY'
import plistlib
import sys

with open(sys.argv[1], 'wb') as file:
    plistlib.dump({
        'CFBundleDevelopmentRegion': 'en',
        'CFBundleExecutable': 'KeyboardTapProbe',
        'CFBundleIdentifier': 'com.saxon.keyboard-tap-probe',
        'CFBundleName': 'Saxon Keyboard Tap Probe',
        'CFBundleDisplayName': 'Saxon Keyboard Tap Probe',
        'CFBundlePackageType': 'APPL',
        'CFBundleShortVersionString': '1.0',
        'CFBundleVersion': '1',
        'LSBackgroundOnly': True,
        'NSAccessibilityUsageDescription': 'The probe tests whether macOS delivers keyboard events to an active event tap.',
    }, file, sort_keys=True)
PY
codesign --force --sign - \
  --identifier com.saxon.keyboard-tap-probe \
  --requirements '=designated => identifier "com.saxon.keyboard-tap-probe"' \
  "$APP_BUNDLE"
codesign --verify --deep --strict "$APP_BUNDLE"
echo "Built and signed: $APP_BUNDLE"
echo 'Stable permission identity: com.saxon.keyboard-tap-probe'
echo "Run in the current terminal with: \"$APP_EXECUTABLE\""
