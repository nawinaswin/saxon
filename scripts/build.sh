#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(dirname "$SCRIPT_DIR")"

echo "Building Saxon..."

cmake -S "$REPO_DIR/daemon" -B "$REPO_DIR/build/daemon" -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$REPO_DIR/build/daemon" --parallel

echo "Build complete."
