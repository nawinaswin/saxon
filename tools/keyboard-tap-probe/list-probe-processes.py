#!/usr/bin/env python3
"""List running Saxon probe executables, including duplicate instances."""

import subprocess
import sys


NAMES = (
    "KeyboardTapProbe",
    "DeviceControlProcessProbe",
    "DeviceControlAppProbe",
)


def main() -> int:
    result = subprocess.run(
        ["ps", "-axo", "pid=,ppid=,etime=,command="],
        check=True,
        capture_output=True,
        text=True,
    )
    matches = []
    for line in result.stdout.splitlines():
        if any(name in line for name in NAMES):
            matches.append(line.strip())

    if not matches:
        print("No running Saxon keyboard/device-control probe processes found.")
        return 0

    print("PID PPID ELAPSED COMMAND")
    for line in matches:
        print(line)
    print(f"Found {len(matches)} matching process(es).")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.CalledProcessError as error:
        print(f"Could not inspect the process list: {error}", file=sys.stderr)
        raise SystemExit(error.returncode)
