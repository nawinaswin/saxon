#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(dirname "$SCRIPT_DIR")"

if [ -z "${DEVELOPER_DIR:-}" ]; then
    if [ -d /Applications/Xcode.app/Contents/Developer ]; then
        export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
    elif [ -d /Applications/Xcode-beta.app/Contents/Developer ]; then
        export DEVELOPER_DIR=/Applications/Xcode-beta.app/Contents/Developer
    fi
fi

xcodebuild -quiet \
    -project "$REPO_DIR/macos/Saxon/Saxon.xcodeproj" \
    -scheme Saxon -configuration Release \
    -destination "platform=macOS,arch=$(uname -m)" \
    -derivedDataPath "$REPO_DIR/build/xcode" \
    CODE_SIGN_IDENTITY=- CODE_SIGNING_REQUIRED=NO build

echo "App built: $REPO_DIR/build/xcode/Build/Products/Release/Saxon.app"
