#!/bin/bash
set -euo pipefail
exec python3 "$(dirname "$0")/lifecycle.py" install --profile "${PROFILE:-release}" "$@"
