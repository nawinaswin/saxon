#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(dirname "$SCRIPT_DIR")"
LAUNCH_AGENTS_DIR="$HOME/Library/LaunchAgents"
PLIST_NAME="com.saxon.dictation.plist"
INSTALL_DIR="$HOME/Applications/Saxon"

echo "Uninstalling Saxon..."

for label in com.saxon.dictation com.saxon.dictationd com.local.dictationd; do
    launchctl bootout "gui/$(id -u)/$label" 2>/dev/null || true
    rm -f "$LAUNCH_AGENTS_DIR/$label.plist"
done
rm -rf "$INSTALL_DIR"
rm -rf "$HOME/Applications/Saxon.app"
rm -f "$HOME/bin/saxdictationctl"
rm -f /tmp/saxdictationd.sock

echo "Uninstall complete."
echo ""
echo "Your models, history, and config are left in place at"
echo "  ~/Library/Application Support/Saxon"
echo "Delete that folder too if you want them gone."
