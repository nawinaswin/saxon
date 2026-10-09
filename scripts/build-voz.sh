#!/bin/bash
set -euo pipefail
exec python3 "$(dirname "$0")/build-macos.py" voz --profile "${PROFILE:-dev}" "$@"
