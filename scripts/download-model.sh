#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODELS_DIR="$HOME/Library/Application Support/Saxon/models"
BASE_URL="https://huggingface.co/ggerganov/whisper.cpp/resolve/main"

if [ $# -lt 1 ]; then
    echo "Usage: $0 <model-file>"
    echo "Example: $0 ggml-small.bin"
    echo ""
    echo "Available models:"
    echo "  ggml-small.bin"
    echo "  ggml-small.en.tiktoken"
    echo "  ggml-medium.bin"
    echo "  ggml-medium.en.tiktoken"
    echo "  ggml-large-v3.bin"
    echo "  ggml-large-v3.en.tiktoken"
    exit 1
fi

MODEL_FILE="$1"
mkdir -p "$MODELS_DIR"

echo "Downloading $MODEL_FILE..."
curl -L -o "$MODELS_DIR/$MODEL_FILE" "$BASE_URL/$MODEL_FILE"

echo "Downloaded to: $MODELS_DIR/$MODEL_FILE"
