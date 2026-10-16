"""Development-session exit handling; no real apps, launchd, or user data."""
import signal
import subprocess
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import lifecycle


class DevelopmentExitTests(unittest.TestCase):
    def test_normal_quit_succeeds(self):
        result = lifecycle.run_development_app([sys.executable, "-c", "pass"])
        self.assertEqual(result.returncode, 0)

    def test_sigterm_stop_succeeds(self):
        result = lifecycle.run_development_app([
            sys.executable, "-c",
            "import os, signal; os.kill(os.getpid(), signal.SIGTERM)",
        ])
        self.assertEqual(result.returncode, -signal.SIGTERM)

    def test_nonzero_exit_still_fails(self):
        with self.assertRaises(subprocess.CalledProcessError) as failure:
            lifecycle.run_development_app([sys.executable, "-c", "raise SystemExit(7)"])
        self.assertEqual(failure.exception.returncode, 7)

    def test_crash_still_fails(self):
        # Simulate a crash without creating a crash report/core dump.
        result = subprocess.CompletedProcess(["fixture-app"], -signal.SIGSEGV)
        with patch.object(lifecycle.subprocess, "run", return_value=result):
            with self.assertRaises(subprocess.CalledProcessError) as failure:
                lifecycle.run_development_app(["fixture-app"])
        self.assertEqual(failure.exception.returncode, -signal.SIGSEGV)


if __name__ == "__main__":
    unittest.main()
