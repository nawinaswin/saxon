#!/usr/bin/env python3
"""Exercise make failures, no-op builds and GUI-only package identity changes.

Mutates only build artifacts, never source files, installations or user data.
Run serially with other builds. The initial build must have working dependencies.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from workflow_common import REPO, Layout, run, write_json


def digest(path): return hashlib.sha256(path.read_bytes()).hexdigest()


def requirement(path):
    result = subprocess.run(["codesign", "-d", "-r-", str(path)], capture_output=True, text=True, check=True)
    return next(line.lstrip("# ") for line in (result.stdout + result.stderr).splitlines() if line.lstrip("# ").startswith("designated =>"))


def main():
    layout = Layout(os.environ.get("PROFILE", "dev"))
    reports = layout.build / "test-results"
    reports.mkdir(parents=True, exist_ok=True)
    results = {}
    with open(reports / "build-verification.log", "wb") as log:
        def build(env=None):
            return subprocess.run(["make", "-j3", "all"], cwd=REPO, env=env, stdout=log, stderr=log).returncode
        def package():
            run([sys.executable, REPO / "scripts/build-macos.py", "package", "--profile", layout.profile], stdout=log, stderr=log)
        try:
            assert build() == 0, "Initial build failed"
            products = Path(json.loads((layout.build / "voz-products.json").read_text())["directory"])
            app_source = layout.build / "xcode/Build/Products" / layout.configuration / "Saxon.app"
            binaries = [layout.build / "daemon/saxdictationd", layout.build / "daemon/saxdictationctl",
                        products / "vozd", products / "voz", app_source / "Contents/MacOS/Saxon",
                        layout.artifact / "Contents/MacOS/Saxon", layout.executable(layout.artifact)]
            before = [(digest(path), path.stat().st_mtime_ns) for path in binaries]
            assert build() == 0, "Incremental build failed"
            assert before == [(digest(path), path.stat().st_mtime_ns) for path in binaries], "No-op build changed executables"
            results["no_op_build"] = "passed"
            # A deliberate codesign failure must reach make and leave the
            # previous complete artifact usable, without an unsigned stage.
            env = dict(os.environ, SAXON_SIGNING_IDENTITY="Saxon-Nonexistent-Test-Identity")
            assert build(env) != 0, "make swallowed the signing failure"
            assert before[-2:] == [(digest(path), path.stat().st_mtime_ns) for path in binaries[-2:]]
            assert not (layout.build / (layout.name + ".staging.app")).exists()
            run(["codesign", "--verify", "--deep", "--strict", layout.artifact], stdout=log, stderr=log)
            results["make_failure_propagation"] = "passed"
            # A changed GUI resource changes the outer app seal while leaving
            # the independently signed engine bundle byte-for-byte identical.
            engine = layout.engine(layout.artifact)
            engine_before = {str(path.relative_to(engine)): digest(path) for path in engine.rglob("*") if path.is_file()}
            requirement_before = requirement(engine)
            gui_before = digest(layout.artifact / "Contents/_CodeSignature/CodeResources")
            fixture = app_source / "Contents/Resources/workflow-build-test.txt"
            assert not fixture.exists(), "Unexpected preexisting resource fixture"
            try:
                fixture.write_text("temporary GUI resource fixture\n")
                package()
                assert digest(layout.artifact / "Contents/_CodeSignature/CodeResources") != gui_before
                assert requirement(engine) == requirement_before
                if os.environ.get("SAXON_SIGNING_IDENTITY", "-") == "-":
                    assert engine_before == {str(path.relative_to(engine)): digest(path) for path in engine.rglob("*") if path.is_file()}
                results["gui_only_engine_identity"] = "passed"
            finally:
                fixture.unlink(missing_ok=True)
                package()
        except Exception as error:
            results["failure"] = type(error).__name__ + ": " + str(error)
            raise
        finally:
            write_json(reports / "build-results.json", results)
    print(json.dumps(results, indent=2))


if __name__ == "__main__": main()
