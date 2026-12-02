"""Shared paths and safe filesystem operations for the macOS workflow."""
from __future__ import annotations
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile

REPO = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("SAXON_BUILD_ROOT", REPO / "build")).resolve()


class Layout:
    def __init__(self, profile="dev", home=None):
        if profile not in ("dev", "release"):
            raise ValueError("PROFILE must be dev or release")
        self.profile = profile
        self.home = Path(home or Path.home()).resolve()
        self.name = "Saxon Dev" if profile == "dev" else "Saxon"
        self.bundle_id = "com.saxon.dev" if profile == "dev" else "com.saxon.app"
        self.engine_id = "com.saxon.dev.engine" if profile == "dev" else "com.saxon.engine"
        self.label = "com.saxon.dev.dictation" if profile == "dev" else "com.saxon.dictation"
        self.configuration = "Debug" if profile == "dev" else "Release"
        self.build = BUILD / profile
        self.artifact = self.build / (self.name + ".app")
        self.gui_app_source = self.build / "gui-source" / "Saxon.app"
        self.app = self.home / "Applications" / (self.name + ".app")
        self.data = self.home / "Library/Application Support" / self.name
        self.cache = self.home / "Library/Caches" / self.name
        self.logs = self.home / "Library/Logs" / self.name
        self.config = self.data / "config.json"
        self.plist = self.home / "Library/LaunchAgents" / (self.label + ".plist")
        suffix = profile if self.home == Path.home().resolve() else hashlib.sha256(str(self.home).encode()).hexdigest()[:10]
        self.runtime = Path(f"/tmp/saxon-{os.getuid()}-{suffix}")
        self.socket = self.runtime / "daemon.sock"
        self.cli = self.home / "bin" / ("saxdictationctl-dev" if profile == "dev" else "saxdictationctl")
        self.project_local = home is None and profile == "dev"
        if self.project_local:
            self.local = REPO / ".local" / "dev"
            self.app = self.artifact
            self.data = self.local / "data"
            self.cache = self.local / "cache"
            self.logs = self.local / "logs"
            self.config = self.data / "config.json"
            self.runtime = self.local / "run"
            self.socket = self.runtime / "daemon.sock"
            self.plist = self.runtime / "run.plist"
            self.cli = REPO / "scripts/dev-ctl"


    @staticmethod
    def engine(app):
        return Path(app) / "Contents/Helpers/Saxon Engine.app"

    @classmethod
    def executable(cls, app, name="saxdictationd"):
        return cls.engine(app) / "Contents/MacOS" / name

    def env(self):
        env = dict(os.environ, SAXDICTATIOND_SOCKET=str(self.socket),
                    SAXON_VOZ_CACHE_ROOT=str(self.data / "models/voz"))
        if self.project_local:
            env["SAXON_PREFERENCES_FILE"] = str(self.data / "preferences.plist")
            env["SAXON_LAUNCH_AGENT_PLIST"] = str(self.plist)
            env["SAXON_KARABINER_CLI"] = str(self.cli)
            env["TMPDIR"] = str(self.cache) + "/"
        return env


def run(args, **kwargs):
    return subprocess.run([str(x) for x in args], check=True, **kwargs)


def capture(args):
    return run(args, stdout=subprocess.PIPE, text=True).stdout.strip()


def developer_env():
    env = os.environ.copy()
    module_cache = BUILD / "clang-module-cache"
    module_cache.mkdir(parents=True, exist_ok=True)
    env["CLANG_MODULE_CACHE_PATH"] = str(module_cache)
    if not env.get("DEVELOPER_DIR"):
        for name in ("Xcode.app", "Xcode-beta.app"):
            path = Path("/Applications") / name / "Contents/Developer"
            if path.is_dir():
                env["DEVELOPER_DIR"] = str(path)
                break
    return env


def atomic_write(path, content, mode=0o600):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix="." + path.name, dir=path.parent)
    try:
        os.fchmod(fd, mode)
        with os.fdopen(fd, "wb") as file:
            file.write(content)
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary): os.unlink(temporary)


def write_json(path, content):
    atomic_write(path, (json.dumps(content, indent=2) + "\n").encode())


def write_plist(path, content):
    atomic_write(path, plistlib.dumps(content), 0o644)


def remove_owned(path, parent):
    """Never follow a final symlink or delete a parent/home by mistake."""
    path, parent = Path(path), Path(parent).resolve()
    if path.parent.resolve() != parent or path.name in ("", ".", ".."):
        raise ValueError(f"Refusing removal outside {parent}: {path}")
    if path.is_symlink() or path.is_file(): path.unlink()
    elif path.exists(): shutil.rmtree(path)


def secure_directory(path):
    path = Path(path)
    if path.is_symlink(): raise ValueError(f"Refusing symlink directory: {path}")
    path.mkdir(parents=True, mode=0o700, exist_ok=True)
    if path.stat().st_uid != os.getuid(): raise ValueError(f"Directory is not owned by this user: {path}")
    path.chmod(0o700)
