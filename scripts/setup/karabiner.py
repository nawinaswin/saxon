#!/usr/bin/env python3
"""Export/install Saxon's optional F5 rule without editing active profiles."""
import argparse
import json
from pathlib import Path
import shlex
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from workflow_common import Layout, atomic_write


def rule(layout):
    command = lambda action: shlex.join([str(layout.cli), action])
    return {
        "title": f"{layout.name}: hold F5 to dictate",
        "rules": [{
            "description": f"{layout.name}: F5 down starts, F5 up stops dictation",
            "manipulators": [{
                "type": "basic",
                "from": {"key_code": "f5", "modifiers": {"optional": ["any"]}},
                "to": [{"shell_command": command("f5-down"), "repeat": False}],
                "to_after_key_up": [{"shell_command": command("f5-up")}],
            }],
        }],
    }


def install_asset(layout):
    destination = (layout.home / ".config/karabiner/assets/complex_modifications" /
                   f"saxon-{layout.profile}.json")
    atomic_write(destination, (json.dumps(rule(layout), indent=2) + "\n").encode())
    return destination


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=("dev", "release"), default="dev")
    parser.add_argument("--install", action="store_true",
                        help="Install the rule asset for manual selection in Karabiner")
    args = parser.parse_args()
    layout = Layout(args.profile)
    if args.install:
        print(f"Rule asset installed: {install_asset(layout)}")
        print("Enable it in Karabiner → Complex Modifications. Keep only one F5 dictation rule enabled.")
    else:
        print(json.dumps(rule(layout), indent=2))


if __name__ == "__main__":
    main()
