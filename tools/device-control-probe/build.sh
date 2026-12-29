#!/bin/sh
set -eu

REPO_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BUILD_DIR="$REPO_ROOT/build/device-control-probe"
SOURCE="$REPO_ROOT/tools/device-control-probe/device_control_probe.swift"
CLI_EXECUTABLE="$BUILD_DIR/DeviceControlProcessProbe"
APP_BUNDLE="$BUILD_DIR/Saxon Device Control App Probe.app"
APP_CONTENTS="$APP_BUNDLE/Contents"
APP_EXECUTABLE="$APP_CONTENTS/MacOS/DeviceControlAppProbe"
CLI_ID="com.saxon.device-control-probe.process"
APP_ID="com.saxon.device-control-probe.app"

mkdir -p "$BUILD_DIR" "$APP_CONTENTS/MacOS"

xcrun swiftc -O -D PROBE_STANDALONE \
  -target "$(uname -m)-apple-macos15.0" \
  -module-cache-path "$BUILD_DIR/ModuleCache" \
  -framework ApplicationServices -framework CoreGraphics \
  "$SOURCE" -o "$CLI_EXECUTABLE"
codesign --force --sign - --identifier "$CLI_ID" \
  --requirements "=designated => identifier \"$CLI_ID\"" \
  "$CLI_EXECUTABLE"
codesign --verify --strict "$CLI_EXECUTABLE"

xcrun swiftc -O -D PROBE_APP_BUNDLE \
  -target "$(uname -m)-apple-macos15.0" \
  -module-cache-path "$BUILD_DIR/ModuleCache" \
  -framework ApplicationServices -framework CoreGraphics \
  "$SOURCE" -o "$APP_EXECUTABLE"
python3 - "$APP_CONTENTS/Info.plist" <<'PY'
import plistlib
import sys

with open(sys.argv[1], 'wb') as file:
    plistlib.dump({
        'CFBundleDevelopmentRegion': 'en',
        'CFBundleExecutable': 'DeviceControlAppProbe',
        'CFBundleIdentifier': 'com.saxon.device-control-probe.app',
        'CFBundleName': 'Saxon Device Control App Probe',
        'CFBundleDisplayName': 'Saxon Device Control App Probe',
        'CFBundlePackageType': 'APPL',
        'CFBundleShortVersionString': '1.0',
        'CFBundleVersion': '1',
        'LSBackgroundOnly': True,
        'NSAccessibilityUsageDescription': 'This probe compares permission checks and immediately invalidates brief active and passive event tap tests.',
    }, file, sort_keys=True)
PY
codesign --force --sign - --identifier "$APP_ID" \
  --requirements "=designated => identifier \"$APP_ID\"" \
  "$APP_BUNDLE"
codesign --verify --deep --strict "$APP_BUNDLE"

echo "Built standalone process: $CLI_EXECUTABLE"
echo "Standalone code identity: $CLI_ID"
echo "Built app bundle: $APP_BUNDLE"
echo "App bundle identity: $APP_ID"
echo "Run standalone process: \"$CLI_EXECUTABLE\""
echo "Run bundled executable: \"$APP_EXECUTABLE\""
