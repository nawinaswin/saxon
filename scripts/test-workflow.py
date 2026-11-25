#!/usr/bin/env python3
"""Executed component and macOS lifecycle tests; all writes use fixture data."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
import wave
from unittest.mock import patch
import lifecycle
from workflow_common import BUILD, REPO, Layout, remove_owned, run, write_json


def digest(path): return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def seed_legacy(layout):
    layout.data.mkdir(parents=True)
    config = json.loads((REPO / "config/config.example.json").read_text())
    config["whisper"]["model_dir"] = str(layout.data / "models")
    config["history"]["database_path"] = str(layout.data / "history.db")
    config["history"]["retention_days"] = 36500
    config["custom_setting"] = {"preserve": "fixture"}
    config["cloud"]["api_key"] = "fixture-secret-do-not-log"
    write_json(layout.config, config)
    with sqlite3.connect(layout.data / "history.db") as db:
        db.execute("CREATE TABLE transcriptions (id INTEGER PRIMARY KEY AUTOINCREMENT, timestamp TEXT NOT NULL, duration_ms INTEGER, model TEXT, language TEXT, text TEXT NOT NULL, metadata TEXT)")
        db.execute("INSERT INTO transcriptions VALUES (1, '2099-01-01T00:00:00Z', 1000, 'fixture', 'en', 'Private fixture transcript', '{}')")
    (layout.data / "models").mkdir()
    (layout.data / "models/fixture.bin").write_bytes(b"persistent model fixture")
    (layout.data / "audio").mkdir()
    (layout.data / "audio/fixture.wav").write_bytes(b"persistent audio fixture")
    prefs = layout.home / "Library/Preferences" / (layout.bundle_id + ".plist")
    prefs.parent.mkdir(parents=True)
    prefs.write_bytes(plistlib.dumps({"cursorAnimationEnabled": False}))
    if layout.profile == "release":
        legacy = layout.home / "Applications/Saxon"
        legacy.mkdir(parents=True)
        for name in ("saxdictationd", "saxdictationctl", "vozd"):
            (legacy / name).write_bytes(b"legacy executable fixture")
        (legacy / "user-note.txt").write_text("keep this unrelated file")
        layout.cli.parent.mkdir(parents=True)
        shutil.copy2(legacy / "saxdictationctl", layout.cli)
        cache = layout.home / "Library/Caches/desert-ant-models/desert-ant-labs/voz"
        cache.mkdir(parents=True)
        (cache / "fixture-model").write_bytes(b"legacy model fixture")
    return layout.config.read_bytes()


def checks(layout):
    with sqlite3.connect(layout.data / "history.db") as db:
        assert db.execute("PRAGMA user_version").fetchone()[0] == 1
        assert db.execute("SELECT text FROM transcriptions WHERE id=1").fetchone() == ("Private fixture transcript",)
        assert "audio_path" in {row[1] for row in db.execute("PRAGMA table_info(transcriptions)")}
    assert json.loads(layout.config.read_text())["custom_setting"]["preserve"] == "fixture"
    assert layout.config.stat().st_mode & 0o777 == 0o600
    assert (layout.data / "audio/fixture.wav").read_bytes() == b"persistent audio fixture"
    assert (layout.data / "models/fixture.bin").read_bytes() == b"persistent model fixture"
    prefs = layout.home / "Library/Preferences" / (layout.bundle_id + ".plist")
    assert plistlib.loads(prefs.read_bytes())["cursorAnimationEnabled"] is False


def gui_smoke(layout, report_dir):
    report = report_dir / "gui.json"
    report.unlink(missing_ok=True)
    for tab in ("models", "general", "appearance"):
        (report_dir / ("gui.json." + tab + ".png")).unlink(missing_ok=True)
    suite = "com.saxon.smoke." + str(os.getpid())
    env = dict(layout.env(), SAXON_GUI_SMOKE_OUTPUT=str(report), SAXON_PREFERENCES_SUITE=suite)
    with open(report_dir / "gui.log", "wb") as log:
        result = subprocess.run([str(layout.app / "Contents/MacOS/Saxon")], env=env,
                                stdout=log, stderr=log, timeout=30)
    assert result.returncode == 0, "GUI smoke process failed"
    assert report.exists(), "GUI smoke did not produce a report"
    assert all(json.loads(report.read_text()).values()), report.read_text()
    for tab in ("models", "general", "appearance"):
        assert (report_dir / ("gui.json." + tab + ".png")).stat().st_size > 0
    # Only the uniquely named test suite, never com.saxon.dev or com.saxon.app.
    subprocess.run(["defaults", "delete", suite], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def lifecycle_tests(profile, report_dir, gui=False):
    with tempfile.TemporaryDirectory(prefix="saxon-workflow-") as temporary:
        layout = Layout(profile, Path(temporary) / "fixture-home")
        runtime = layout.runtime
        process = None
        original = seed_legacy(layout)
        try:
            lifecycle.install(layout, manage_launchd=False)
            assert (layout.data / "config.pre-v1.json").read_bytes() == original
            assert layout.cli.is_symlink()
            if profile == "release":
                assert not (layout.home / "Applications/Saxon/saxdictationd").exists()
                assert (layout.home / "Applications/Saxon/user-note.txt").exists()
                assert (layout.data / "models/voz/desert-ant-labs/voz/fixture-model").read_bytes() == b"legacy model fixture"
            process = lifecycle.launch_daemon(layout, layout.app)
            status = lifecycle.request(layout, "status")
            assert status["ok"] and status["pid"] == process.pid and status["protocol_version"] == 1
            assert status["microphone_authorization"] in ("authorized", "denied", "restricted", "not_determined")
            for active in ({"pending_recording": True}, {"state": "loading"}, {"downloading_voz": True}):
                with patch.object(lifecycle, "request", return_value=active):
                    try: lifecycle.stop(layout, manage_launchd=False)
                    except RuntimeError: pass
                    else: raise AssertionError("Lifecycle stopped a daemon with pending work")
                assert process.poll() is None
            assert lifecycle.request(layout, "voz_status")["voz"]["available"]
            verdict = lifecycle.request(layout, "get_input_injection")["injection"]["available"]
            run([layout.cli, "permissions"], env=layout.env(), stdout=subprocess.DEVNULL)
            # Duplicate startup must fail without stealing the first socket.
            with open(report_dir / "duplicate.log", "wb") as log:
                duplicate = subprocess.run([str(layout.executable(layout.app)), "--config", str(layout.config)], env=layout.env(), stdout=log, stderr=log, timeout=10)
            assert duplicate.returncode != 0
            assert process.poll() is None and lifecycle.request(layout, "status")["ok"]
            checks(layout)
            if gui: gui_smoke(layout, report_dir)
            run([sys.executable, REPO / "scripts/tests/test_voz_helper.py", layout.executable(layout.app, "vozd")], env=layout.env())
            assert lifecycle.request(layout, "set_retention", {"mode": "count", "count": 123, "retain_audio": True})["ok"]
            config_after = layout.config.read_bytes()
            engine_before = digest(layout.executable(layout.app))
            engine_inode = layout.executable(layout.app).stat().st_ino
            lifecycle.stop(layout, manage_launchd=False)
            process.wait(timeout=10)
            assert not layout.socket.exists()
            assert not lifecycle.processes(lifecycle.code_paths(layout, layout.app))
            process = None
            lifecycle.install(layout, manage_launchd=False)
            assert layout.config.read_bytes() == config_after
            assert layout.cli.is_symlink()
            assert digest(layout.executable(layout.app)) == engine_before
            assert layout.executable(layout.app).stat().st_ino == engine_inode, "Unchanged reinstall replaced the signed executable"
            process = lifecycle.launch_daemon(layout, layout.app)
            assert lifecycle.request(layout, "get_input_injection")["injection"]["available"] == verdict
            checks(layout)
            lifecycle.stop(layout, manage_launchd=False)
            process.wait(timeout=10)
            process = None
            # Failure after staging restores the old code and exact config.
            with patch.object(lifecycle, "migrate", side_effect=RuntimeError("injected migration failure")):
                try: lifecycle.install(layout, manage_launchd=False)
                except RuntimeError as error: assert "injected" in str(error)
                else: raise AssertionError("Injected install failure was swallowed")
            assert digest(layout.executable(layout.app)) == engine_before
            assert layout.config.read_bytes() == config_after
            # Future versions are preserved and refused, never downgraded.
            future = json.loads(config_after)
            future["schema_version"] = 999
            write_json(layout.config, future)
            before = layout.config.read_bytes()
            try: lifecycle.migrate(layout)
            except ValueError: pass
            else: raise AssertionError("Future config accepted")
            assert layout.config.read_bytes() == before
            layout.config.write_bytes(config_after)
            # Malformed configuration and future databases fail without being
            # rewritten or having private contents included in diagnostics.
            layout.config.write_text('{"private":"fixture-secret-do-not-log",')
            failed = subprocess.run([str(layout.executable(layout.app)), "--config", str(layout.config)], env=layout.env(), capture_output=True, timeout=10)
            assert failed.returncode != 0 and b"fixture-secret-do-not-log" not in failed.stderr
            layout.config.write_bytes(config_after)
            with sqlite3.connect(layout.data / "history.db") as db: db.execute("PRAGMA user_version=999")
            before_db = digest(layout.data / "history.db")
            failed = subprocess.run([str(layout.executable(layout.app)), "--config", str(layout.config)], env=layout.env(), capture_output=True, timeout=10)
            assert failed.returncode != 0 and digest(layout.data / "history.db") == before_db
            with sqlite3.connect(layout.data / "history.db") as db: db.execute("PRAGMA user_version=1")
            with patch.dict(os.environ, {"CONFIRM": ""}), patch.object(sys.stdin, "isatty", return_value=False):
                try: lifecycle.purge(layout, manage_launchd=False)
                except RuntimeError as error: assert "confirmation" in str(error)
                else: raise AssertionError("Unconfirmed purge accepted")
            assert layout.data.exists()
            lifecycle.uninstall(layout, manage_launchd=False)
            assert not layout.app.exists() and not layout.cli.is_symlink()
            checks(layout)
            external = layout.home / "external-model.bin"
            external.write_bytes(b"not owned by Saxon")
            lifecycle.purge(layout, confirmed=True, manage_launchd=False)
            assert not layout.data.exists() and external.exists()
            assert not (layout.home / "Library/Preferences" / (layout.bundle_id + ".plist")).exists()
            if profile == "release":
                assert (layout.home / "Library/Caches/desert-ant-models/desert-ant-labs/voz/fixture-model").exists()
        finally:
            if process and process.poll() is None:
                process.terminate()
                process.wait(timeout=10)
            remove_owned(runtime, runtime.parent)


def launchd_tests(profile, report_dir):
    with tempfile.TemporaryDirectory(prefix="saxon-launchd-") as temporary:
        layout = Layout(profile, Path(temporary) / "fixture-home")
        layout.label = "com.saxon.workflow-test." + str(os.getpid())
        layout.plist = layout.home / "Library/LaunchAgents" / (layout.label + ".plist")
        try:
            lifecycle.install(layout, manage_launchd=False)
            lifecycle.launch_agent(layout)
            assert lifecycle.job_loaded(layout.label)
            initial = lifecycle.request(layout, "status")
            assert initial["ok"]
            # KeepAlive should relaunch a daemon after an orderly shutdown.
            assert lifecycle.request(layout, "shutdown")["ok"]
            time.sleep(4)
            lifecycle.wait_ready(layout)
            assert lifecycle.request(layout, "status")["pid"] != initial["pid"]
            lifecycle.bootout(layout.label)
            lifecycle.uninstall(layout, manage_launchd=False)
            assert not lifecycle.job_loaded(layout.label)
            assert not lifecycle.processes(lifecycle.code_paths(layout, layout.app))
        finally:
            lifecycle.bootout(layout.label)
            lifecycle.terminate_paths(lifecycle.code_paths(layout, layout.app))
            remove_owned(layout.runtime, layout.runtime.parent)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile", default=os.environ.get("PROFILE", "dev"))
    parser.add_argument("--gui", action="store_true")
    parser.add_argument("--speech", action="store_true")
    parser.add_argument("--launchd", action="store_true")
    args = parser.parse_args()
    layout = Layout(args.profile)
    report_dir = layout.build / "test-results"
    report_dir.mkdir(parents=True, exist_ok=True)
    results = {}
    try:
        if args.speech:
            sample = Path(os.environ.get("SAXON_SPEECH_FIXTURE", REPO / "voz/sample-speech-10m.wav"))
            run([sys.executable, REPO / "scripts/tests/test_voz_helper.py", layout.executable(layout.artifact, "vozd"), sample])
            with tempfile.TemporaryDirectory(prefix="saxon-speech-") as temporary:
                pcm = Path(temporary) / "sample.pcm"
                with wave.open(str(sample), "rb") as audio:
                    assert audio.getnchannels() == 1 and audio.getsampwidth() == 2
                    rate = audio.getframerate()
                    pcm.write_bytes(audio.readframes(rate * 8))
                run([layout.build / "daemon/test_voz_engine", "--real-helper", layout.executable(layout.artifact, "vozd"), pcm, str(rate)])
            results["real_voz_speech"] = "passed"
        elif args.launchd:
            launchd_tests(args.profile, report_dir)
            results["isolated_launch_agent"] = "passed"
        else:
            if not args.gui:
                run([sys.executable, REPO / "scripts/tests/test_lifecycle.py"])
                run([sys.executable, REPO / "scripts/tests/test_setup.py"])
                results["development_exit_handling"] = "passed"
                run(["ctest", "--test-dir", layout.build / "daemon", "--output-on-failure", "--no-tests=error", "--timeout", "30"])
                results["cpp"] = "passed"
                run([REPO / "scripts/test-app.sh"], env=dict(os.environ, PROFILE=args.profile))
                results["swift_ipc_preferences"] = "passed"
            lifecycle_tests(args.profile, report_dir, gui=args.gui)
            results["installation_migration_reinstall_uninstall"] = "passed"
            results["gui_rendering"] = "passed" if args.gui else "not run (make test-gui)"
            results["live_permission_grant"] = "not run (requires user-controlled macOS grant)"
        print(json.dumps(results, indent=2))
    except Exception as error:
        results["failure"] = type(error).__name__ + ": " + str(error)
        raise
    finally:
        write_json(report_dir / ("gui-results.json" if args.gui else "launchd-results.json" if args.launchd else "speech-results.json" if args.speech else "results.json"), results)


if __name__ == "__main__": main()
