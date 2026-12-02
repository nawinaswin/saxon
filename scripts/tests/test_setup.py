"""Shortcut asset generation and installation, using an isolated home."""
import json
from pathlib import Path
import shlex
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from setup.karabiner import install_asset, rule
from workflow_common import Layout


class ShortcutSetupTests(unittest.TestCase):
    def test_hold_release_and_shell_quoting(self):
        layout = Layout("dev")
        layout.cli = Path("/tmp/a directory/it's a $command/dev-ctl")
        manipulator = rule(layout)["rules"][0]["manipulators"][0]
        self.assertFalse(manipulator["to"][0]["repeat"])
        self.assertEqual(shlex.split(manipulator["to"][0]["shell_command"]),
                         [str(layout.cli), "f5-down"])
        self.assertEqual(shlex.split(manipulator["to_after_key_up"][0]["shell_command"]),
                         [str(layout.cli), "f5-up"])

    def test_install_leaves_active_profile_and_other_assets_untouched(self):
        with tempfile.TemporaryDirectory() as home:
            layout = Layout("dev", home)
            config = Path(home) / ".config/karabiner/karabiner.json"
            config.parent.mkdir(parents=True)
            config.write_text('{"profiles": [{"name": "Existing shortcuts"}]}')
            before = config.read_bytes()
            destination = install_asset(layout)
            first = destination.read_bytes()
            self.assertEqual(json.loads(first), rule(layout))
            self.assertEqual(install_asset(layout).read_bytes(), first)
            release = install_asset(Layout("release", home))
            self.assertNotEqual(release, destination)
            self.assertEqual(destination.read_bytes(), first)
            self.assertEqual(config.read_bytes(), before)


if __name__ == "__main__":
    unittest.main()
