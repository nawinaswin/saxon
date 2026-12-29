#!/usr/bin/env python3
"""Create a Terminal-scoped Karabiner rule for the standalone route probe."""

import argparse
import json
from pathlib import Path
import shlex


def configuration(binary: Path) -> dict:
    def command(event: str) -> str:
        return shlex.join([str(binary), "send", event])

    return {
        "title": "Saxon Keyboard Route Probe (F5)",
        "rules": [{
            "description": (
                "Suppress the built-in Dictation/F5 key and route press/release "
                "to SaxonKarabinerRouteProbe"
            ),
            "manipulators": [{
                "type": "basic",
                "from": {
                    "key_code": "f5",
                    "modifiers": {"optional": ["any"]},
                },
                "to": [{"shell_command": command("down"), "repeat": False}],
                "to_after_key_up": [{"shell_command": command("up")}],
            }],
        }],
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", required=True, type=Path,
                        help="Path to the built SaxonKarabinerRouteProbe executable")
    parser.add_argument("--output", required=True, type=Path,
                        help="Where to write the importable Karabiner rule JSON")
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(configuration(args.binary.resolve()), indent=2) + "\n")


if __name__ == "__main__":
    main()
