#!/usr/bin/env python3
"""Install/run/uninstall without conflating code, persistent data, and TCC."""
import argparse
import fcntl
import filecmp
import json
import os
from pathlib import Path
import plistlib
import shutil
import signal
import socket
import stat
import subprocess
import sys
import time
from types import SimpleNamespace
from workflow_common import BUILD, REPO, Layout, atomic_write, remove_owned, run, secure_directory, write_json, write_plist, developer_env

LSREGISTER = Path("/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister")


def request(layout, command, params=None):
    with socket.socket(socket.AF_UNIX) as client:
        client.settimeout(5)
        client.connect(str(layout.socket))
        message = {"command": command}
        if params is not None: message["params"] = params
        client.sendall((json.dumps(message) + "\n").encode())
        return json.loads(client.makefile().readline())


def migrate(layout):
    """Version 1 adds owned runtime/cache paths; existing settings stay intact."""
    for path in (layout.data, layout.cache, layout.logs, layout.runtime): secure_directory(path)
    existing = layout.config.read_bytes() if layout.config.exists() else None
    config = json.loads(existing or (REPO / "config/config.example.json").read_bytes())
    version = config.get("schema_version", 0)
    if not isinstance(version, int) or version > 1 or version < 0:
        raise ValueError("Unsupported configuration schema; refusing to downgrade")
    if version == 0:
        if existing is not None:
            backup = layout.data / "config.pre-v1.json"
            if not backup.exists(): atomic_write(backup, existing)
        config["schema_version"] = 1
        # These are the installer-owned endpoints. Model/database/custom audio
        # paths and unknown settings are never replaced during an upgrade.
        config.setdefault("daemon", {})["socket_path"] = str(layout.socket)
        config["daemon"]["log_path"] = str(layout.logs / "daemon.log")
        voz = config.setdefault("voz", {})
        if not voz.get("cache_root"): voz["cache_root"] = str(layout.data / "models/voz")
        legacy_helper = str(layout.home / "Applications/Saxon/vozd")
        if voz.get("helper_path") in (None, "", legacy_helper): voz["helper_path"] = ""
        if existing is None:
            config.setdefault("whisper", {})["model_dir"] = str(layout.data / "models")
            config.setdefault("history", {})["database_path"] = str(layout.data / "history.db")
            config.setdefault("audio", {})["ffmpeg_path"] = "ffmpeg"
        write_json(layout.config, config)
    # Migrate only Voz's own SDK subtree, leaving the shared SDK cache intact.
    legacy = layout.home / "Library/Caches/desert-ant-models/desert-ant-labs/voz"
    destination = layout.data / "models/voz/desert-ant-labs/voz"
    managed_cache = str(layout.data / "models/voz")
    if layout.profile == "release" and config.get("voz", {}).get("cache_root") == managed_cache and legacy.is_dir() and not destination.exists():
        destination.parent.mkdir(parents=True, exist_ok=True)
        temporary = destination.with_name("voz.migrating")
        remove_owned(temporary, temporary.parent)
        shutil.copytree(legacy, temporary)
        temporary.rename(destination)
    (layout.data / "models").mkdir(exist_ok=True)
    return config


def processes(paths):
    # comm contains the executable path without arguments (which may be private).
    output = run(["ps", "-axo", "pid=,comm="], stdout=subprocess.PIPE, text=True).stdout
    wanted = {str(p) for p in paths}
    return [int(parts[0]) for line in output.splitlines() if len(parts := line.strip().split(None, 1)) == 2 and parts[1] in wanted]


def code_paths(layout, app):
    return [Path(app) / "Contents/MacOS/Saxon", *[layout.executable(app, n) for n in ("saxdictationd", "vozd", "voz")]]


def terminate_paths(paths):
    for pid in processes(paths):
        try: os.kill(pid, signal.SIGTERM)
        except ProcessLookupError: pass
    deadline = time.monotonic() + 8
    while processes(paths) and time.monotonic() < deadline: time.sleep(0.1)
    for pid in processes(paths):
        try: os.kill(pid, signal.SIGKILL)
        except ProcessLookupError: pass
    deadline = time.monotonic() + 3
    while processes(paths) and time.monotonic() < deadline: time.sleep(0.1)
    if processes(paths): raise RuntimeError("A Saxon process did not exit")


def check_idle(layout):
    sockets = [layout.socket]
    if layout.project_local:
        # Older make-run sessions used the home Application Support config
        # before dev became fully project-local. Consult its socket so the
        # safety check can inspect, rather than misclassify, a live daemon.
        legacy_config = layout.home / "Library/Application Support" / layout.name / "config.json"
        try:
            legacy_values = json.loads(legacy_config.read_text())
            legacy_socket = legacy_values.get("daemon", {}).get("socket_path")
            if legacy_socket:
                sockets.append(Path(legacy_socket))
        except (OSError, ValueError, AttributeError):
            pass
    if layout.profile == "release" and layout.home == Path.home().resolve(): sockets.append(Path("/tmp/saxdictationd.sock"))
    daemon_paths = [layout.executable(layout.artifact),
                    layout.executable(layout.home / "Applications" / (layout.name + ".app")),
                    layout.home / "Applications/Saxon/saxdictationd"]
    daemon_unresponsive = False
    reached_daemon = False
    for path in sockets:
        try:
            status = request(SimpleNamespace(socket=path), "status")
            reached_daemon = True
        except (OSError, ValueError):
            daemon_unresponsive = daemon_unresponsive or bool(processes(daemon_paths))
            continue
        if status.get("recording") or status.get("pending_recording") or status.get("downloading_voz") or status.get("state") in ("recording", "transcribing", "loading"):
            raise RuntimeError("Finish or discard the current recording/transcription before changing the installation")
    if daemon_unresponsive and not reached_daemon:
        raise RuntimeError("A running daemon is unresponsive; inspect its log before stopping it to avoid losing pending audio")


def job_loaded(label):
    return subprocess.run(["launchctl", "print", f"gui/{os.getuid()}/{label}"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0


def bootout(label):
    if job_loaded(label):
        run(["launchctl", "bootout", f"gui/{os.getuid()}/{label}"])
        deadline = time.monotonic() + 10
        while job_loaded(label) and time.monotonic() < deadline: time.sleep(0.1)
        if job_loaded(label): raise RuntimeError(f"LaunchAgent still loaded: {label}")


def stop(layout, manage_launchd=True, check_pending=True):
    if check_pending: check_idle(layout)
    if manage_launchd: bootout(layout.label)
    paths = code_paths(layout, layout.app)
    if layout.home == Path.home().resolve(): paths += code_paths(layout, layout.artifact)
    terminate_paths(paths)
    if layout.socket.exists():
        info = layout.socket.lstat()
        if stat.S_ISSOCK(info.st_mode) and info.st_uid == os.getuid(): layout.socket.unlink()


def register(app, remove=False):
    if app.exists(): run([LSREGISTER, "-u" if remove else "-f", app], stdout=subprocess.DEVNULL)


def wait_ready(layout, process=None):
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        if process and process.poll() is not None: break
        try:
            if request(layout, "status").get("ok"): return
        except (OSError, ValueError): pass
        time.sleep(0.1)
    raise RuntimeError(f"Daemon did not become ready; inspect {layout.logs / 'daemon.log'}")


def launch_daemon(layout, app, debug=False):
    migrate(layout)
    command = [layout.executable(app), "--config", layout.config]
    if debug: command.append("--debug")
    rotate_log(layout.logs / "daemon.log")
    with open(layout.logs / "daemon.log", "ab") as log:
        process = subprocess.Popen([str(x) for x in command], env=layout.env(), stdout=log, stderr=log)
    try: wait_ready(layout, process)
    except Exception:
        process.terminate()
        process.wait(timeout=10)
        raise
    return process


def rotate_log(path):
    if not path.exists() or path.stat().st_size < 10 * 1024 * 1024: return
    path.with_suffix(".log.3").unlink(missing_ok=True)
    for index in (2, 1):
        previous = path.with_suffix(f".log.{index}")
        if previous.exists(): previous.rename(path.with_suffix(f".log.{index + 1}"))
    path.rename(path.with_suffix(".log.1"))


def launch_agent(layout, app=None, persistent=True):
    app = app or layout.app
    plist = layout.plist if persistent else layout.runtime / "run.plist"
    rotate_log(layout.logs / "daemon.log")
    values = plistlib.loads((REPO / "launchd/com.saxon.dictation.plist").read_bytes())
    values.update({
        "Label": layout.label,
        "ProgramArguments": [str(layout.executable(app)), "--config", str(layout.config)],
        "RunAtLoad": True, "KeepAlive": True, "ThrottleInterval": 3,
        "ProcessType": "Interactive", "AssociatedBundleIdentifiers": [layout.bundle_id, layout.engine_id],
        "StandardOutPath": str(layout.logs / "daemon.log"), "StandardErrorPath": str(layout.logs / "daemon.log"),
        "EnvironmentVariables": {"SAXDICTATIOND_SOCKET": str(layout.socket),
                                 "TMPDIR": str(layout.cache) + "/",
                                 "SAXON_VOZ_CACHE_ROOT": str(layout.data / "models/voz"),
                                 "PATH": os.environ.get("PATH", "/usr/bin:/bin:/usr/sbin:/sbin")},
    })
    write_plist(plist, values)
    run(["launchctl", "bootstrap", f"gui/{os.getuid()}", plist])
    wait_ready(layout)


def validate_bundle(layout, app):
    for path in [*code_paths(layout, app), layout.executable(app, "saxdictationctl")]:
        if not path.is_file(): raise RuntimeError(f"Incomplete app bundle: {path}")
    info = plistlib.loads((Path(app) / "Contents/Info.plist").read_bytes())
    if info.get("CFBundleIdentifier") != layout.bundle_id: raise RuntimeError("Bundle/profile mismatch")
    run(["codesign", "--verify", "--deep", "--strict", app])


def stop_legacy(layout, manage_launchd):
    if layout.profile != "release": return
    legacy = layout.home / "Applications/Saxon"
    if legacy.is_symlink(): raise RuntimeError(f"Refusing legacy cleanup through a symlink: {legacy}")
    if manage_launchd:
        for label in ("com.saxon.dictationd", "com.local.dictationd"): bootout(label)
    terminate_paths([legacy / name for name in ("saxdictationd", "vozd")])


def cleanup_legacy(layout, manage_launchd):
    if layout.profile != "release": return
    stop_legacy(layout, manage_launchd)
    legacy = layout.home / "Applications/Saxon"
    for label in ("com.saxon.dictationd", "com.local.dictationd"):
        (layout.plist.parent / (label + ".plist")).unlink(missing_ok=True)
    for name in ("saxdictationd", "vozd", "saxdictationctl"):
        (legacy / name).unlink(missing_ok=True)
    if legacy.exists() and not any(legacy.iterdir()): legacy.rmdir()
    # Do not follow or erase a socket owned by another user/process.
    old_socket = Path("/tmp/saxdictationd.sock")
    if layout.home == Path.home().resolve() and old_socket.exists():
        info = old_socket.lstat()
        if stat.S_ISSOCK(info.st_mode) and info.st_uid == os.getuid(): old_socket.unlink()


def owned_cli(layout):
    expected = layout.executable(layout.app, "saxdictationctl")
    legacy = layout.home / "Applications/Saxon/saxdictationctl"
    if layout.cli.is_symlink():
        allowed = [expected]
        if layout.profile == "release": allowed.append(legacy)
        return layout.cli.resolve() in [path.resolve() for path in allowed]
    if not layout.cli.is_file(): return False
    if layout.profile == "release" and legacy.is_file() and filecmp.cmp(layout.cli, legacy, shallow=False): return True
    identifier = subprocess.run(["codesign", "-dv", layout.cli], capture_output=True, text=True).stderr
    return "Identifier=saxdictationctl\n" in identifier


def code_identity(path):
    result = run(["codesign", "-d", "--verbose=4", "-r-", path], capture_output=True, text=True)
    lines = (result.stdout + result.stderr).splitlines()
    cdhash = next((line.split("=", 1)[1] for line in lines if line.startswith("CDHash=")), None)
    requirement = next((line.lstrip("# ") for line in lines if "designated =>" in line), None)
    if not cdhash or not requirement: raise RuntimeError(f"Cannot read code identity: {path}")
    return {"cdhash": cdhash, "requirement": requirement}


def unregister_build_copies(layout):
    # Registration is path-scoped, unlike TCC. Keep compiler/staging copies out
    # of app lookup after installing the canonical bundle; never reset grants.
    legacy_xcode = layout.build / "xcode/Build/Products" / layout.configuration / "Saxon.app"
    for app in (layout.artifact, layout.gui_app_source, legacy_xcode):
        register(layout.engine(app), remove=True)
        register(app, remove=True)


def install(layout, manage_launchd=True):
    if layout.project_local: raise RuntimeError("Project-local development does not install; use make run")
    validate_bundle(layout, layout.artifact)
    check_idle(layout)
    if layout.app.exists():
        info = plistlib.loads((layout.app / "Contents/Info.plist").read_bytes())
        if info.get("CFBundleIdentifier") != layout.bundle_id:
            raise RuntimeError(f"Refusing to replace an unrelated application: {layout.app}")
    previous_engine = None
    if layout.engine(layout.app).exists():
        try: previous_engine = code_identity(layout.engine(layout.app))
        except (OSError, RuntimeError, subprocess.CalledProcessError): pass
    next_engine = code_identity(layout.engine(layout.artifact))
    unchanged = False
    if layout.app.exists():
        try:
            validate_bundle(layout, layout.app)
            unchanged = code_identity(layout.app)["cdhash"] == code_identity(layout.artifact)["cdhash"]
        except (OSError, RuntimeError, subprocess.CalledProcessError):
            pass  # A damaged installation must be replaced, not reused.
    expected_cli = layout.executable(layout.app, "saxdictationctl")
    if (layout.cli.exists() or layout.cli.is_symlink()) and not owned_cli(layout):
        raise RuntimeError(f"Refusing to replace unrelated executable or symlink: {layout.cli}")
    layout.app.parent.mkdir(parents=True, exist_ok=True)
    stage = layout.app.with_name("." + layout.name + ".installing.app")
    backup = layout.app.with_name("." + layout.name + ".previous.app")
    remove_owned(stage, stage.parent)
    if backup.exists(): raise RuntimeError(f"Previous rollback bundle exists: {backup}; inspect before retrying")
    if not unchanged:
        shutil.copytree(layout.artifact, stage)
        validate_bundle(layout, stage)
    old_config = layout.config.read_bytes() if layout.config.exists() else None
    old_plist = layout.plist.read_bytes() if layout.plist.exists() else None
    old_jobs = []
    if manage_launchd:
        labels = [layout.label]
        if layout.profile == "release": labels += ["com.saxon.dictationd", "com.local.dictationd"]
        old_jobs = [layout.plist.parent / (label + ".plist") for label in labels
                    if job_loaded(label) and (layout.plist.parent / (label + ".plist")).exists()]
    stop(layout, manage_launchd)
    stop_legacy(layout, manage_launchd)
    if not unchanged:
        if layout.app.exists(): layout.app.rename(backup)
        stage.rename(layout.app)
    try:
        migrate(layout)
        if manage_launchd:
            unregister_build_copies(layout)
            register(layout.app)
            register(layout.engine(layout.app))
            launch_agent(layout)
        layout.cli.parent.mkdir(parents=True, exist_ok=True)
        cli_stage = layout.cli.with_name("." + layout.cli.name + ".installing")
        cli_stage.unlink(missing_ok=True)
        cli_stage.symlink_to(expected_cli)
        os.replace(cli_stage, layout.cli)
    except Exception:
        stop(layout, manage_launchd, check_pending=False)
        if manage_launchd:
            register(layout.engine(layout.app), remove=True)
            register(layout.app, remove=True)
        if not unchanged:
            remove_owned(layout.app, layout.app.parent)
            if backup.exists(): backup.rename(layout.app)
        if manage_launchd and layout.app.exists():
            register(layout.app)
            register(layout.engine(layout.app))
        if old_config is not None: atomic_write(layout.config, old_config)
        else: layout.config.unlink(missing_ok=True)
        if old_plist is not None:
            atomic_write(layout.plist, old_plist)
        else: layout.plist.unlink(missing_ok=True)
        for previous in old_jobs: run(["launchctl", "bootstrap", f"gui/{os.getuid()}", previous])
        raise
    remove_owned(backup, backup.parent)
    cleanup_legacy(layout, manage_launchd)
    print(f"Installed {layout.app}; persistent data retained in {layout.data}")
    print("Bundle unchanged; existing executable files retained." if unchanged else "Application bundle updated.")
    if previous_engine and previous_engine["requirement"] != next_engine["requirement"]:
        print("Engine permission identity changed. An old checked permission entry may not authorize this build.")
    elif previous_engine:
        print("Engine permission identity unchanged; no permission reset performed.")
    print(f"Typing permission owner: {layout.engine(layout.app)} ({layout.engine_id})")
    print(f"CLI shortcut (symlink, not another installation): {layout.cli}")


def remove_user_data(layout, delete_models=False):
    """Remove this profile's managed user data, optionally retaining models."""
    if layout.data.is_symlink():
        raise RuntimeError(f"Refusing to remove user data through a symlink: {layout.data}")
    if layout.data.exists():
        for path in layout.data.iterdir():
            if path.name == "models" and not delete_models:
                continue
            remove_owned(path, layout.data)
    if delete_models:
        remove_owned(layout.data / "models", layout.data)
    for path in (layout.cache, layout.logs):
        remove_owned(path, path.parent)
    if layout.project_local:
        # Project-local AppStorage is kept beside the profile's config/history.
        (layout.data / "preferences.plist").unlink(missing_ok=True)
    else:
        for bundle in (layout.bundle_id, layout.engine_id):
            prefs = layout.home / "Library/Preferences" / (bundle + ".plist")
            if layout.home == Path.home().resolve():
                result = subprocess.run(["defaults", "delete", bundle], capture_output=True)
                if result.returncode and prefs.exists():
                    raise RuntimeError(f"Could not remove preferences: {bundle}")
            else:
                prefs.unlink(missing_ok=True)


def uninstall(layout, manage_launchd=True, remove_app=True,
              delete_user_data=False, delete_models=False):
    stop(layout, manage_launchd)
    if remove_app:
        if manage_launchd:
            register(layout.engine(layout.app), remove=True)
            register(layout.app, remove=True)
        layout.plist.unlink(missing_ok=True)
        # The dev control script is part of the checkout, not an installed link.
        if not layout.project_local and owned_cli(layout): layout.cli.unlink()
        remove_owned(layout.app, layout.app.parent)
        cleanup_legacy(layout, manage_launchd)
    if delete_user_data:
        remove_user_data(layout, delete_models=delete_models)
        print("Removed managed settings, history, recordings, preferences, cache and logs.")
        if delete_models:
            print("Removed downloaded models from the profile's managed model directory.")
        else:
            print(f"Downloaded models retained: {layout.data / 'models'}")
    elif delete_models:
        remove_owned(layout.data / "models", layout.data)
        print(f"Removed downloaded models from {layout.data / 'models'}.")
        print(f"Settings, history, recordings, preferences, cache and logs retained: {layout.data}")
    else:
        print(f"User data and downloaded models retained: {layout.data}")
    if remove_app:
        if layout.project_local:
            print("Development app bundle and temporary LaunchAgent removed; the checkout CLI script remains.")
        else:
            print("Application code, its LaunchAgent and its CLI link removed.")
    else:
        print(f"Application left in place: {layout.app}.")
        if manage_launchd and layout.app.exists() and layout.plist.exists():
            # Bring the retained installation back after any requested data
            # cleanup. A fresh default config/log is recreated if needed.
            launch_agent(layout, layout.app)
            print("The retained app's LaunchAgent was restarted.")
        else:
            print("The daemon was stopped.")


def confirm(action, expected):
    supplied = os.environ.get("CONFIRM", "")
    if not supplied and sys.stdin.isatty(): supplied = input(f"{action}\nType {expected!r} to confirm: ")
    if supplied != expected: raise RuntimeError(f"Explicit confirmation required: CONFIRM={expected!r}")


def purge(layout, confirmed=False, manage_launchd=True):
    if not confirmed: confirm(f"Permanently delete {layout.name} data, history, recordings, models and preferences at {layout.data}.", "DELETE " + layout.name)
    uninstall(layout, manage_launchd)
    for path in (layout.data, layout.cache, layout.logs): remove_owned(path, path.parent)
    if layout.profile == "release":
        legacy_log = layout.home / "Library/Logs/saxdictationd.log"
        if legacy_log.is_file() or legacy_log.is_symlink(): legacy_log.unlink()
    # Keep the locked inode stable while a lifecycle command holds it. The
    # empty private runtime directory is ephemeral and disappears on reboot.
    if layout.runtime.exists():
        for path in layout.runtime.iterdir():
            if path.name != "workflow.lock": remove_owned(path, layout.runtime)
    if not layout.project_local:
        for bundle in (layout.bundle_id, layout.engine_id):
            prefs = layout.home / "Library/Preferences" / (bundle + ".plist")
            if layout.home == Path.home().resolve():
                result = subprocess.run(["defaults", "delete", bundle], capture_output=True)
                if result.returncode and prefs.exists(): raise RuntimeError(f"Could not remove preferences: {bundle}")
            else: prefs.unlink(missing_ok=True)
    print("Owned persistent data purged. External model paths and the shared legacy SDK cache were not deleted.")


def clean(layout):
    if processes(code_paths(layout, layout.artifact)): raise RuntimeError("Stop make run/debug before cleaning its executables")
    remove_owned(layout.build, BUILD)
    if (BUILD / "swiftpm").exists():
        run(["xcrun", "swift", "package", "--package-path", REPO / "voz", "--scratch-path", BUILD / "swiftpm", "clean"], env=developer_env())
    print("Build products cleaned; dependency downloads and all user data retained.")


def run_development_app(command, **kwargs):
    # Quit/restart can terminate the GUI with SIGTERM. This is a normal end to
    # a development session, not a failed build. Keep real failures visible.
    result = subprocess.run([str(x) for x in command], **kwargs)
    if result.returncode == -signal.SIGTERM:
        print("Development session stopped.")
    else:
        result.check_returncode()
    return result


def run_development(layout, component=None):
    if layout.profile != "dev": raise RuntimeError("run/debug use PROFILE=dev; install the release profile for normal use")
    validate_bundle(layout, layout.artifact)
    stop(layout)
    migrate(layout)
    try:
        register(layout.artifact)
        register(layout.engine(layout.artifact))
        if component == "voz":
            print("vozd speaks JSON Lines on stdin; use the protocol tests for framed audio.")
            run(["xcrun", "lldb", "--", layout.executable(layout.artifact, "vozd")], env=layout.env())
        else:
            # Same launchd attribution as installation, without installing or
            # replacing binaries. A runtime plist does not start on login.
            launch_agent(layout, layout.artifact, persistent=False)
            if component == "daemon":
                pids = processes([layout.executable(layout.artifact)])
                if len(pids) != 1: raise RuntimeError("Could not identify the development daemon")
                command = ["xcrun", "lldb", "-p", str(pids[0])]
            else:
                command = [layout.artifact / "Contents/MacOS/Saxon"]
                if component == "app": command = ["xcrun", "lldb", "--", *command]
            if component is None:
                rotate_log(layout.logs / "app.log")
                with open(layout.logs / "app.log", "ab") as log:
                    run_development_app(command, env=layout.env(), stdout=log, stderr=log)
            else: run(command, env=layout.env())
    finally:
        bootout(layout.label)
        terminate_paths(code_paths(layout, layout.artifact))


def diagnose(layout):
    active_app = layout.app if layout.app.exists() else layout.artifact
    print(json.dumps({"profile": layout.profile, "application": str(layout.app), "engine_bundle_id": layout.engine_id,
                      "configuration": str(layout.config), "logs": str(layout.logs), "socket": str(layout.socket)}, indent=2))
    for app in (active_app, layout.engine(active_app)):
        if app.exists(): run(["codesign", "-d", "-r-", app])
    print("Installed application:", layout.app, "present=" + str(layout.app.exists()))
    print("Build artifact (not an extra installation):", layout.artifact)
    print("CLI symlink:", layout.cli, "->", layout.cli.resolve())
    try:
        print(json.dumps(request(layout, "get_input_injection"), indent=2))
        status = request(layout, "status")
        print(json.dumps({key: status.get(key) for key in ("pid", "protocol_version", "microphone_authorization")}, indent=2))
    except (OSError, ValueError): print("Daemon unavailable; no permission prompt was raised.")
    print("Diagnostics exclude configuration contents, transcripts, audio and API keys. TCC databases are never modified.")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("command", choices=["install", "uninstall", "purge", "clean", "reset-dev", "reset-permissions", "prepare-run", "run", "debug", "diagnose"])
    parser.add_argument("--profile", default=os.environ.get("PROFILE", "dev"))
    parser.add_argument("--component", choices=["app", "daemon", "voz"], default="app")
    parser.add_argument("--service", default=os.environ.get("SERVICE") or "Accessibility", choices=["Accessibility", "Microphone", "ScreenCapture", "AppleEvents"])
    app_group = parser.add_mutually_exclusive_group()
    app_group.add_argument("--remove-app", dest="remove_app", action="store_true")
    app_group.add_argument("--keep-app", dest="remove_app", action="store_false")
    user_data_group = parser.add_mutually_exclusive_group()
    user_data_group.add_argument("--delete-user-data", dest="delete_user_data", action="store_true")
    user_data_group.add_argument("--keep-user-data", dest="delete_user_data", action="store_false")
    model_group = parser.add_mutually_exclusive_group()
    model_group.add_argument("--delete-models", dest="delete_models", action="store_true")
    model_group.add_argument("--keep-models", dest="delete_models", action="store_false")
    parser.set_defaults(remove_app=None, delete_user_data=None, delete_models=None)
    args = parser.parse_args()
    if args.command == "install" and args.profile == "dev":
        raise RuntimeError("The dev profile is project-local; use make run. Install the separate release profile with make PROFILE=release install.")
    layout = Layout(args.profile)
    if layout.project_local and args.command == "purge":
        raise RuntimeError("Use make reset-dev for a confirmed project-local dev purge.")
    secure_directory(layout.runtime)
    with open(layout.runtime / "workflow.lock", "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if args.command == "prepare-run":
            if layout.profile != "dev": raise RuntimeError("prepare-run is only available for the dev profile")
            stop(layout)
        elif args.command == "debug": run_development(layout, args.component)
        elif args.command == "run": run_development(layout)
        elif args.command == "uninstall":
            choices = [args.remove_app, args.delete_user_data, args.delete_models]
            if any(choice is None for choice in choices) and sys.stdin.isatty():
                print(f"Uninstall choices for {layout.name}:")
                prompts = (
                    ("Remove the app, helpers, LaunchAgent and CLI link?", True),
                    ("Delete settings, transcription history, recordings, preferences, cache and logs?", False),
                    ("Delete downloaded models from Saxon's managed model folder?", False),
                )
                answers = []
                for given, (prompt, default) in zip(choices, prompts):
                    if given is not None:
                        answers.append(given)
                        continue
                    suffix = "Y/n" if default else "y/N"
                    answer = input(f"  {prompt} [{suffix}] ").strip().lower()
                    answers.append(default if not answer else answer in ("y", "yes"))
                remove_app, delete_user_data, delete_models = answers
            else:
                remove_app = True if args.remove_app is None else args.remove_app
                delete_user_data = False if args.delete_user_data is None else args.delete_user_data
                delete_models = False if args.delete_models is None else args.delete_models
            if not (remove_app or delete_user_data or delete_models):
                print("Nothing selected; no changes made.")
            else:
                uninstall(layout, remove_app=remove_app,
                          delete_user_data=delete_user_data, delete_models=delete_models)
        elif args.command == "reset-dev":
            if layout.profile != "dev": raise RuntimeError("reset-dev cannot reset production")
            purge(layout)
            clean(layout)
        elif args.command == "reset-permissions":
            if layout.profile != "dev": raise RuntimeError("Permission resets are development-only")
            confirm("Reset this development app's selected permission; other apps are unaffected.", "RESET dev permissions")
            stop(layout)
            for bundle in (layout.bundle_id, layout.engine_id): run(["tccutil", "reset", args.service, bundle])
        else: globals()[args.command](layout)


if __name__ == "__main__":
    try: main()
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"Workflow failed: {error}", file=sys.stderr)
        sys.exit(1)
