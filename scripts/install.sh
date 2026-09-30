#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(dirname "$SCRIPT_DIR")"

INSTALL_DIR="$HOME/Applications/Saxon"
MODELS_DIR="$HOME/Library/Application Support/Saxon/models"
CONFIG_DIR="$HOME/Library/Application Support/Saxon"
LOG_DIR="$HOME/Library/Logs"
LAUNCH_AGENTS_DIR="$HOME/Library/LaunchAgents"
# com.saxon.dictation is the service id. The two earlier labels are also booted
# out and removed, so installing over any previous build never leaves an
# orphaned daemon running alongside the new one.
AGENT_LABEL="com.saxon.dictation"
LEGACY_AGENT_LABELS="com.saxon.dictationd com.local.dictationd"
PLIST_NAME="$AGENT_LABEL.plist"
BUILD_DIR="$REPO_DIR/build/daemon"
APP_SOURCE="$REPO_DIR/build/xcode/Build/Products/Release/Saxon.app"
APP_DEST="$HOME/Applications/Saxon.app"

echo "Installing Saxon..."

if [ ! -x "$BUILD_DIR/saxdictationd" ] || [ ! -x "$BUILD_DIR/saxdictationctl" ] || [ ! -d "$APP_SOURCE" ]; then
    echo "Build the daemon, CLI, and app first with: make all" >&2
    exit 1
fi

mkdir -p "$INSTALL_DIR"
mkdir -p "$MODELS_DIR"
mkdir -p "$CONFIG_DIR"
mkdir -p "$LOG_DIR"
mkdir -p "$LAUNCH_AGENTS_DIR"

launchctl bootout "gui/$(id -u)/$AGENT_LABEL" 2>/dev/null || true
rm -f "$LAUNCH_AGENTS_DIR/$AGENT_LABEL.plist"
for stale in $LEGACY_AGENT_LABELS; do
    launchctl bootout "gui/$(id -u)/$stale" 2>/dev/null || true
    rm -f "$LAUNCH_AGENTS_DIR/$stale.plist"
done

cp "$BUILD_DIR/saxdictationd" "$INSTALL_DIR/saxdictationd"
chmod +x "$INSTALL_DIR/saxdictationd"

cp "$BUILD_DIR/saxdictationctl" "$INSTALL_DIR/saxdictationctl"
chmod +x "$INSTALL_DIR/saxdictationctl"

# Install saxdictationctl to $HOME/bin for Karabiner access
mkdir -p "$HOME/bin"
cp "$BUILD_DIR/saxdictationctl" "$HOME/bin/saxdictationctl"
chmod +x "$HOME/bin/saxdictationctl"

if [ ! -f "$CONFIG_DIR/config.json" ]; then
    cp "$REPO_DIR/config/config.example.json" "$CONFIG_DIR/config.json"
    echo "Created config at $CONFIG_DIR/config.json"
fi

# Reuse models already downloaded for whisper-cli without copying large files.
MODEL_SOURCE_DIR="${WHISPER_MODEL_DIR:-$HOME/whisper.cpp/models}"
for model in ggml-tiny.bin ggml-small.bin ggml-medium.bin ggml-large-v3.bin; do
    if [ -f "$MODEL_SOURCE_DIR/$model" ] && [ ! -e "$MODELS_DIR/$model" ] && [ ! -L "$MODELS_DIR/$model" ]; then
        ln -s "$MODEL_SOURCE_DIR/$model" "$MODELS_DIR/$model"
    fi
done

ditto "$APP_SOURCE" "$APP_DEST"

cp "$REPO_DIR/launchd/$PLIST_NAME" "$LAUNCH_AGENTS_DIR/$PLIST_NAME"

# Expand placeholders in plist
sed -i '' "s|__INSTALL_DIR__|$INSTALL_DIR|g" "$LAUNCH_AGENTS_DIR/$PLIST_NAME"
sed -i '' "s|__LOG_PATH__|$LOG_DIR/saxdictationd.log|g" "$LAUNCH_AGENTS_DIR/$PLIST_NAME"
sed -i '' "s|__CONFIG_PATH__|$CONFIG_DIR/config.json|g" "$LAUNCH_AGENTS_DIR/$PLIST_NAME"

launchctl bootstrap "gui/$(id -u)" "$LAUNCH_AGENTS_DIR/$PLIST_NAME"

ready=false
for attempt in {1..30}; do
    if "$INSTALL_DIR/saxdictationctl" status >/dev/null 2>&1; then
        ready=true
        break
    fi
    sleep 1
done
if [ "$ready" != true ]; then
    echo "Daemon did not become ready. Check $LOG_DIR/saxdictationd.log" >&2
    exit 1
fi

echo "Installation complete."
echo "Daemon installed at: $INSTALL_DIR/saxdictationd"
echo "Config at: $CONFIG_DIR/config.json"
echo "Logs at: $LOG_DIR/saxdictationd.log"
echo "Menu-bar app: $APP_DEST"
echo ""
echo "Verify with: $HOME/bin/saxdictationctl status"
echo ""
echo "Karabiner config: $REPO_DIR/launchd/saxon-karabiner.json"
