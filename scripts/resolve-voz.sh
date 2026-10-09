#!/bin/bash
set -euo pipefail
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"
if [ -z "${DEVELOPER_DIR:-}" ]; then
    for candidate in /Applications/Xcode.app /Applications/Xcode-beta.app; do
        if [ -d "$candidate" ]; then export DEVELOPER_DIR="$candidate/Contents/Developer"; break; fi
    done
fi
exec xcrun swift package --package-path "$REPO_DIR/voz" --scratch-path "${SAXON_BUILD_ROOT:-$REPO_DIR/build}/swiftpm" resolve
