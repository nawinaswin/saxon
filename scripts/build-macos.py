#!/usr/bin/env python3
"""Incremental component builds and a self-contained, signed macOS bundle."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from workflow_common import BUILD, REPO, Layout, capture, run, write_json, write_plist, developer_env, remove_owned


def daemon(layout, extra):
    root = layout.build / "daemon"
    run(["cmake", "-S", REPO / "daemon", "-B", root,
         "-DCMAKE_BUILD_TYPE=" + layout.configuration,
         "-DCMAKE_OSX_DEPLOYMENT_TARGET=15.0",
         "-DSAXON_PROFILE=" + layout.profile, *extra])
    run(["cmake", "--build", root, "--parallel", os.environ.get("JOBS", "4")])


def voz(layout):
    # SwiftPM owns incremental compilation. A normal build honors Package.resolved.
    args = ["xcrun", "swift", "build", "--package-path", str(REPO / "voz"),
            "--scratch-path", str(BUILD / "swiftpm"),
            "--configuration", layout.configuration.lower(), "--disable-automatic-resolution"]
    run(args, env=developer_env())  # Both voz and vozd, not just one product.
    result = run(args + ["--show-bin-path"], env=developer_env(), stdout=subprocess.PIPE, text=True)
    write_json(layout.build / "voz-products.json", {"directory": result.stdout.strip()})


def app(layout):
    configuration = os.environ.get("SAXON_GUI_CONFIGURATION", "release").lower()
    if configuration not in ("debug", "release"):
        raise ValueError("SAXON_GUI_CONFIGURATION must be debug or release")
    package = REPO / "macos/Saxon"
    scratch = layout.build / ("swiftpm-gui-" + configuration)
    args = ["xcrun", "swift", "build", "--package-path", package,
            "--scratch-path", scratch, "--cache-path", scratch / "cache",
            "--config-path", scratch / "configuration", "--security-path", scratch / "security",
            "--manifest-cache", "local", "--configuration", configuration,
            "--disable-automatic-resolution", "--disable-sandbox"]
    if configuration == "release":
        args += ["-debug-info-format", "none"]
    run(args, env=developer_env())
    result = run(args + ["--show-bin-path"], env=developer_env(),
                 stdout=subprocess.PIPE, text=True)
    executable_source = Path(result.stdout.strip()) / "Saxon"
    if not executable_source.is_file():
        raise RuntimeError(f"Missing SwiftPM GUI executable: {executable_source}")

    stage = layout.build / "Saxon.gui-source-staging.app"
    remove_owned(stage, layout.build)
    contents = stage / "Contents"
    executable_dir = contents / "MacOS"
    resource_dir = contents / "Resources"
    executable_dir.mkdir(parents=True)
    resource_dir.mkdir()
    shutil.copy2(executable_source, executable_dir / "Saxon")

    iconset = layout.build / "SaxonAppIcon.iconset"
    remove_owned(iconset, layout.build)
    iconset.mkdir()
    icon_source = package / "Saxon/Assets.xcassets/AppIcon.appiconset"
    icon_files = {
        "icon_16x16.png": "icon_16x16@1x.png",
        "icon_16x16@2x.png": "icon_16x16@2x.png",
        "icon_32x32.png": "icon_32x32@1x.png",
        "icon_32x32@2x.png": "icon_32x32@2x.png",
        "icon_128x128.png": "icon_128x128@1x.png",
        "icon_128x128@2x.png": "icon_128x128@2x.png",
        "icon_256x256.png": "icon_256x256@1x.png",
        "icon_256x256@2x.png": "icon_256x256@2x.png",
        "icon_512x512.png": "icon_512x512@1x.png",
        "icon_512x512@2x.png": "icon_512x512@2x.png",
    }
    for destination, source in icon_files.items():
        shutil.copy2(icon_source / source, iconset / destination)
    run(["iconutil", "-c", "icns", "-o", resource_dir / "AppIcon.icns", iconset])

    for name in ("record5.gif", "transcribe5.gif", "model_loading1.gif", "model_loading_static.png"):
        shutil.copy2(REPO / "assets" / name, resource_dir / name)
    info = plistlib.loads((package / "Saxon/Info.plist").read_bytes())
    info.update(CFBundleIdentifier=layout.bundle_id, CFBundleName=layout.name,
                CFBundleDisplayName=layout.name, CFBundleExecutable="Saxon",
                CFBundleIconFile="AppIcon", CFBundleIconName="AppIcon",
                CFBundlePackageType="APPL", LSMinimumSystemVersion="15.0",
                LSApplicationCategoryType="public.app-category.utilities",
                SaxonProfile=layout.profile)
    write_plist(contents / "Info.plist", info)
    layout.gui_app_source.parent.mkdir(parents=True, exist_ok=True)
    remove_owned(layout.gui_app_source, layout.gui_app_source.parent)
    stage.rename(layout.gui_app_source)


def dependencies(binary):
    return [line.strip().split(" (", 1)[0] for line in capture(["otool", "-L", binary]).splitlines()[1:]]


def rpaths(binary):
    return re.findall(r"cmd LC_RPATH\s+cmdsize \d+\s+path (.*?) \(offset", capture(["otool", "-l", binary]))


def resolved_dependencies(source, executable):
    searches = rpaths(source) + rpaths(executable)
    for dependency in dependencies(source):
        if dependency.startswith(("/System/Library/", "/usr/lib/")): continue
        def expand(value):
            return value.replace("@loader_path", str(source.parent)).replace("@executable_path", str(executable.parent))
        candidates = [Path(expand(dependency))]
        if dependency.startswith("@rpath/"):
            candidates = [Path(expand(path)) / dependency[7:] for path in searches]
            swift = Path(capture(["xcrun", "--find", "swiftc"]))
            candidates.append(swift.parent.parent / "lib/swift/macosx" / dependency[7:])
        resolved = next((path.resolve() for path in candidates if path.is_file()), None)
        if resolved is None: raise RuntimeError(f"Unresolved library {dependency} required by {source.name}")
        yield dependency, resolved


def library_inputs(binaries):
    found = set()
    queue = [(binary, binary) for binary in binaries]
    while queue:
        source, executable = queue.pop(0)
        for _, resolved in resolved_dependencies(source, executable):
            if resolved not in found:
                found.add(resolved)
                queue.append((resolved, executable))
    return sorted(found)


def minimum_macos(binaries):
    versions = ["15.0"]
    for binary in binaries:
        commands = capture(["otool", "-l", binary])
        versions += re.findall(r"\bminos ([0-9.]+)", commands)
        versions += re.findall(r"cmd LC_VERSION_MIN_MACOSX\s+cmdsize \d+\s+version ([0-9.]+)", commands)
    return max(versions, key=lambda value: tuple(map(int, value.split("."))))


def relocate_libraries(engine, binaries):
    frameworks = engine / "Contents/Frameworks"
    frameworks.mkdir()
    queue = [(source, target, source) for source, target in binaries]
    copied = {}
    while queue:
        source, target, executable = queue.pop(0)
        for dependency, resolved in resolved_dependencies(source, executable):
            name = resolved.name
            previous = copied.get(name)
            if previous and previous != resolved: raise RuntimeError(f"Library name collision: {name}")
            destination = frameworks / name
            if not previous:
                copied[name] = resolved
                shutil.copy2(resolved, destination)
                destination.chmod(0o755)
                run(["install_name_tool", "-id", "@rpath/" + name, destination])
                queue.append((resolved, destination, executable))
            replacement = ("@loader_path/" if target.parent == frameworks else "@executable_path/../Frameworks/") + name
            run(["install_name_tool", "-change", dependency, replacement, target])
        for path in rpaths(target):
            if path.startswith("/") and not path.startswith(("/System/", "/usr/lib/")):
                run(["install_name_tool", "-delete_rpath", path, target])
    return list(frameworks.iterdir())


def sign(path, identity, identifier=None, debug=False, permissions=None):
    args = ["codesign", "--force", "--sign", identity]
    if identifier: args += ["--identifier", identifier]
    entitlements = plistlib.loads((REPO / "config/dev.entitlements").read_bytes()) if debug else {}
    if permissions: entitlements.update(plistlib.loads((REPO / "config" / (permissions + ".entitlements")).read_bytes()))
    if not debug and identity != "-": args += ["--options", "runtime", "--timestamp"]
    with tempfile.TemporaryDirectory(prefix="saxon-sign-") as temporary:
        if entitlements:
            file = Path(temporary) / "entitlements.plist"
            write_plist(file, entitlements)
            args += ["--entitlements", str(file)]
        run(args + [str(path)])


def fingerprint(paths, settings):
    digest = hashlib.sha256(json.dumps(settings, sort_keys=True).encode())
    for root in paths:
        for path in sorted(root.rglob("*") if root.is_dir() else [root]):
            if path.is_file():
                digest.update(str(path.relative_to(root) if root.is_dir() else path.name).encode())
                digest.update(path.read_bytes())
    return digest.hexdigest()


def package(layout):
    products = Path(json.loads((layout.build / "voz-products.json").read_text())["directory"])
    app_source = layout.gui_app_source
    daemon_source = layout.build / "daemon/saxdictationd"
    cli_source = layout.build / "daemon/saxdictationctl"
    identity = os.environ.get("SAXON_SIGNING_IDENTITY", "-")
    if os.environ.get("SAXON_DISTRIBUTION") == "1" and (layout.profile != "release" or identity == "-"):
        raise RuntimeError("Distribution requires PROFILE=release and SAXON_SIGNING_IDENTITY")
    resources = list(products.glob("*.bundle"))
    tools = [daemon_source, cli_source, products / "vozd", products / "voz"]
    checkouts = BUILD / "swiftpm/checkouts"
    if not checkouts.is_dir():
        raise RuntimeError(f"Missing SwiftPM checkouts needed to package dependency notices: {checkouts}")
    package_notices = []
    for checkout in sorted(checkouts.iterdir()):
        if not checkout.is_dir():
            continue
        package_notices.extend(path for path in checkout.iterdir()
                               if path.is_file() and path.name.lower().startswith(
                                   ("license", "licence", "notice", "copying", "third_party_notices")))
    if not package_notices:
        raise RuntimeError(f"No license or notice files found in SwiftPM checkouts: {checkouts}")
    sources = [app_source, *tools,
               REPO / "config/config.example.json", REPO / "LICENSE",
               REPO / "THIRD_PARTY_NOTICES.md", *resources, *package_notices]
    for source in sources:
        if not source.exists(): raise RuntimeError(f"Missing build product: {source}")
    stamp = layout.build / "package.json"
    libraries = library_inputs(tools)
    minimum = minimum_macos([app_source / "Contents/MacOS/Saxon", *tools, *libraries])
    signature = fingerprint(sources + libraries + [Path(__file__), *sorted((REPO / "config").glob("*.entitlements"))],
                            {"identity": identity, "profile": layout.profile, "minimum_macos": minimum})
    if layout.artifact.exists() and stamp.exists() and json.loads(stamp.read_text()).get("fingerprint") == signature:
        run(["codesign", "--verify", "--deep", "--strict", layout.artifact])
        print(f"Bundle unchanged: {layout.artifact}")
        return
    active_paths = {str(layout.artifact / "Contents/MacOS/Saxon"),
                    *(str(layout.executable(layout.artifact, name)) for name in ("saxdictationd", "vozd", "voz"))}
    for line in capture(["ps", "-axo", "comm="]).splitlines():
        if line.strip() in active_paths:
            raise RuntimeError("Quit make run/debug before replacing its bundle; pending audio must be saved first")
    stage = layout.build / (layout.name + ".staging.app")
    remove_owned(stage, layout.build)
    shutil.copytree(app_source, stage)
    info = plistlib.loads((stage / "Contents/Info.plist").read_bytes())
    info.update(CFBundleIdentifier=layout.bundle_id, CFBundleName=layout.name,
                CFBundleDisplayName=layout.name, SaxonProfile=layout.profile,
                LSMinimumSystemVersion=minimum, LSApplicationCategoryType="public.app-category.productivity")
    write_plist(stage / "Contents/Info.plist", info)
    engine = layout.engine(stage)
    executable_dir = engine / "Contents/MacOS"
    executable_dir.mkdir(parents=True)
    resource_dir = engine / "Contents/Resources"
    resource_dir.mkdir()
    app_icon = app_source / "Contents/Resources/AppIcon.icns"
    if not app_icon.is_file(): raise RuntimeError(f"Missing app icon required by the engine bundle: {app_icon}")
    shutil.copy2(app_icon, resource_dir / "AppIcon.icns")
    pairs = [(daemon_source, executable_dir / "saxdictationd"), (cli_source, executable_dir / "saxdictationctl"),
             (products / "vozd", executable_dir / "vozd"), (products / "voz", executable_dir / "voz")]
    for source, destination in pairs: shutil.copy2(source, destination)
    for resource in resources: shutil.copytree(resource, resource_dir / resource.name)
    shutil.copy2(REPO / "config/config.example.json", stage / "Contents/Resources/config.example.json")
    shutil.copy2(REPO / "LICENSE", stage / "Contents/Resources/LICENSE.txt")
    shutil.copy2(REPO / "THIRD_PARTY_NOTICES.md", stage / "Contents/Resources/THIRD_PARTY_NOTICES.md")
    if package_notices:
        notice_dir = stage / "Contents/Resources/ThirdPartyNotices"
        notice_dir.mkdir()
        for notice in package_notices:
            shutil.copy2(notice, notice_dir / f"{notice.parent.name}-{notice.name}")
    write_plist(engine / "Contents/Info.plist", {
        "CFBundleIdentifier": layout.engine_id, "CFBundleName": layout.name + " Engine",
        "CFBundleDisplayName": layout.name + " Engine", "CFBundleExecutable": "saxdictationd",
        "CFBundleIconFile": "AppIcon",
        "CFBundlePackageType": "APPL", "CFBundleVersion": "2", "CFBundleShortVersionString": "1.1",
        "LSBackgroundOnly": True, "LSMinimumSystemVersion": minimum,
        "NSMicrophoneUsageDescription": "Saxon records microphone audio only when you start dictation.",
        "NSAccessibilityUsageDescription": "Saxon types dictation and can send a paste shortcut to the application you are using.",
        "NSAppleEventsUsageDescription": "The optional command-line paste action asks System Events to paste your dictation.",
    })
    for library in relocate_libraries(engine, pairs): sign(library, identity)
    for _, binary in pairs:
        sign(binary, identity, layout.engine_id + "." + binary.name, debug=layout.profile == "dev",
             permissions="cli" if binary.name == "saxdictationctl" else None)
    sign(engine, identity, layout.engine_id, debug=layout.profile == "dev", permissions="engine")
    for library in (stage / "Contents/MacOS").glob("*.dylib"):
        sign(library, identity)
    sign(stage, identity, layout.bundle_id, debug=layout.profile == "dev")
    run(["codesign", "--verify", "--deep", "--strict", stage])
    remove_owned(layout.artifact, layout.build)
    stage.rename(layout.artifact)
    write_json(stamp, {"fingerprint": signature, "profile": layout.profile, "minimum_macos": minimum,
                       "signing": "ad-hoc" if identity == "-" else "certificate"})
    print(f"Complete bundle: {layout.artifact} (requires macOS {minimum}+ including its dependencies)")
    if identity == "-": print("Ad-hoc signing: macOS permission grants may need to be repeated after changing the app or engine. Use a stable signing identity for production builds.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("component", choices=["daemon", "app", "voz", "package"])
    parser.add_argument("--profile", default=os.environ.get("PROFILE", "dev"))
    args, extra = parser.parse_known_args()
    try:
        layout = Layout(args.profile)
        layout.build.mkdir(parents=True, exist_ok=True)
        if args.component == "daemon": daemon(layout, extra)
        else:
            if extra: parser.error("unexpected arguments")
            globals()[args.component](layout)
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        if args.component == "package" and "layout" in locals():
            remove_owned(layout.build / (layout.name + ".staging.app"), layout.build)
        print(f"Build failed: {error}", file=sys.stderr)
        sys.exit(1)
