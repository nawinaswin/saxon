#!/usr/bin/env python3
"""Download a model atomically into the selected profile's configured directory."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from workflow_common import Layout, run


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("model", help="GGML filename, for example ggml-small.bin")
    parser.add_argument("--profile", default=os.environ.get("PROFILE", "dev"))
    args = parser.parse_args()
    if not re.fullmatch(r"ggml-[A-Za-z0-9_.-]+\.bin", args.model):
        parser.error("Expected a GGML .bin filename without a directory")
    layout = Layout(args.profile)
    config = json.loads(layout.config.read_text()) if layout.config.exists() else {}
    root = Path(config.get("whisper", {}).get("model_dir") or layout.data / "models").expanduser()
    if not root.is_absolute(): raise ValueError("whisper.model_dir must be an absolute path")
    root.mkdir(parents=True, exist_ok=True)
    target = root / args.model
    if target.exists() or target.is_symlink(): raise RuntimeError(f"Model already exists; refusing to overwrite: {target}")
    fd, name = tempfile.mkstemp(prefix="." + args.model + ".", suffix=".partial", dir=root)
    os.close(fd)
    temporary = Path(name)
    try:
        run(["curl", "--fail", "--location", "--retry", "3", "--proto", "=https", "--proto-redir", "=https",
             "--output", temporary, "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/" + args.model])
        if not temporary.stat().st_size: raise RuntimeError("Downloaded model is empty")
        os.link(temporary, target)  # Atomic no-replace publication, same filesystem.
        print(f"Downloaded to {target}")
    finally:
        temporary.unlink(missing_ok=True)


if __name__ == "__main__":
    try: main()
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"Download failed: {error}", file=sys.stderr)
        sys.exit(1)
