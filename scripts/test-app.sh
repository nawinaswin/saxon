#!/bin/bash
set -euo pipefail
REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_BASE="${SAXON_BUILD_ROOT:-$REPO_DIR/build}"
DAEMON_BUILD="$BUILD_BASE/${PROFILE:-dev}/daemon"
if [ -z "${DEVELOPER_DIR:-}" ] && [ -d /Applications/Xcode.app/Contents/Developer ]; then
    export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
fi
TEST_DIR="$(mktemp -d /tmp/saxon-app-tests.XXXXXX)"
SERVER_PID=""
cleanup() {
    if [ -n "$SERVER_PID" ]; then
        kill "$SERVER_PID" 2>/dev/null || true
        wait "$SERVER_PID" 2>/dev/null || true
    fi
    rm -rf "$TEST_DIR"
}
trap cleanup EXIT
"$DAEMON_BUILD/test_model_storage" --export-ipc-fixtures "$TEST_DIR/responses.jsonl"
xcrun swiftc -swift-version 5 -module-cache-path "$BUILD_BASE/swift-test-cache" \
    "$REPO_DIR/macos/Saxon/Saxon/IPC/Models.swift" \
    "$REPO_DIR/macos/Saxon/Saxon/IPC/DaemonClient.swift" \
    "$REPO_DIR/macos/Saxon/Saxon/App/AppState.swift" \
    "$REPO_DIR/macos/Saxon/Saxon/App/UninstallCoordinator.swift" \
    "$REPO_DIR/macos/Saxon/Tests/AppStateTests.swift" -o "$TEST_DIR/test-app"
python3 "$REPO_DIR/scripts/tests/app_fixture_server.py" "$TEST_DIR/daemon.sock" "$TEST_DIR/responses.jsonl" &
SERVER_PID=$!
for attempt in {1..50}; do
    if [ -S "$TEST_DIR/daemon.sock" ]; then break; fi
    sleep 0.1
done
[ -S "$TEST_DIR/daemon.sock" ] || { echo "Fixture server failed to start" >&2; exit 1; }
"$TEST_DIR/test-app" "$TEST_DIR/responses.jsonl" "$TEST_DIR/daemon.sock"
