#!/bin/sh
set -eu

REPO_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BUILD_DIR="$REPO_ROOT/build/keyboard-event-process"
EXECUTABLE="$BUILD_DIR/SaxonKarabinerRouteProbe"
SOURCE="$REPO_ROOT/tools/keyboard-tap-probe/karabiner_route_probe.cpp"

mkdir -p "$BUILD_DIR"
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Werror \
  -mmacosx-version-min=12.0 \
  "$SOURCE" -o "$EXECUTABLE"
codesign --force --sign - \
  --identifier com.saxon.karabiner-route-probe \
  --requirements '=designated => identifier "com.saxon.karabiner-route-probe"' \
  "$EXECUTABLE"
codesign --verify --strict "$EXECUTABLE"

python3 "$REPO_ROOT/tools/keyboard-tap-probe/karabiner_route_config.py" \
  --binary "$EXECUTABLE" \
  --output "$BUILD_DIR/SaxonKeyboardRouteProbe.json"

echo "Built standalone receiver: $EXECUTABLE"
echo "Generated Karabiner rule: $BUILD_DIR/SaxonKeyboardRouteProbe.json"
echo "Run the receiver in a terminal with: \"$EXECUTABLE\" serve"
