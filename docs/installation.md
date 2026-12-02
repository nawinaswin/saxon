> Development uses `make all`, `make run`, and `make debug` from the checkout.
> The dev app is under `build/dev`; its state, preferences, logs, models, and
> runtime socket are under `.local/dev`. `make clean` preserves `.local`.
> A normal per-user app install uses the separate `release` profile below.

# macOS development and installation

## Requirements

- Source targets macOS 15 or newer. Packaging raises the declared minimum if a supplied library requires a newer OS. The local Whisper build used during this audit requires macOS 26, so the resulting bundle declares macOS 26+. To support macOS 15, rebuild that external dependency with a 15.0 deployment target too.
- Apple's Swift 6.2 or newer toolchain with the macOS SDK, CMake 3.20+, Python 3.9+, and a C++20 compiler. SQLite and Apple frameworks come from the macOS SDK.
- A built whisper.cpp checkout or install prefix. The default search location is `~/whisper.cpp`; configure another with `./scripts/build.sh -DWHISPER_ROOT=/path/to/whisper.cpp`. Repeat with `PROFILE=release` for that profile's separate CMake cache.
- Network access on the first SwiftPM build to fetch the versions pinned in `voz/Package.resolved`. `make resolve` is the explicit dependency-resolution command.
- FFmpeg is optional, external, and used only when `audio.backend` is `ffmpeg`. Its default executable is `ffmpeg` on PATH. Core Audio is the default capture backend.

The scripts honor `DEVELOPER_DIR`, otherwise use the selected Apple developer tools, and never change global `xcode-select`. The GUI and Voz use incremental SwiftPM builds; normal GUI builds are optimized, and `make debug` opts into SwiftPM's debug configuration for LLDB. Builds target the current Mac's architecture. Intel builds and older supported macOS versions need separate validation; this workflow was exercised on Apple Silicon.

## Commands

`PROFILE=dev` is the default. Every command selects exactly one profile. Use `PROFILE=release` explicitly for the normal Saxon installation.

| Command | Effect |
| --- | --- |
| `make -j3 all` | Incrementally build C++, SwiftUI with SwiftPM, **both `voz` and `vozd`**, copy resources and dependent libraries, sign and verify one complete app |
| `make test` | Run C++ and Swift interoperability/permission/preferences tests plus isolated install, migration, reinstall, rollback and uninstall tests |
| `make test-build` | Verify no-op compilation, unchanged engine identity after a GUI resource change, and nonzero make failure on invalid signing; run serially with other builds |
| `make test-gui` | Launch the real GUI against fixture data and render Models, General and Appearance without microphone or screen capture |
| `make test-launchd` | Test a uniquely named fixture LaunchAgent, automatic restart and process cleanup |
| `make test-speech` | Transcribe sample audio with packaged Voz and the C++ bridge; requires an already downloaded model, performs no download |
| `make run` | Run the dev bundle directly, with a temporary LaunchAgent and dev data; no installation |
| `make debug` | Same environment, GUI built with SwiftPM's debug configuration under LLDB; enter `run` in LLDB |
| `make debug COMPONENT=daemon` | Attach LLDB to the dev daemon running under launchd |
| `make debug COMPONENT=voz` | Run packaged `vozd` under LLDB; its input is framed JSON Lines/PCM |
| `make PROFILE=release install` / `reinstall` | Build, stage and verify the release app, install it in `~/Applications`, register it, and start its LaunchAgent |
| `make uninstall PROFILE=release` | Ask separately about removing app code, deleting user data, and deleting managed downloaded models; defaults keep data and models |
| `make clean` | Remove the selected profile's build tree and shared SwiftPM compilation products; retain dependency downloads, installed apps and user data |
| `make reset-dev` | Confirmed deletion of **dev** data and installation, then build cleanup; never production or TCC |
| `make reset-permissions SERVICE=Accessibility` | Confirmed, development-only reset of this profile's selected TCC service |
| `make purge PROFILE=release` | Confirmed removal of the app and all profile-owned persistent data, including history, recordings, preferences and managed models |
| `make diagnose` | Paths, signing requirements and live typing permission without prompting or printing config contents |

Run the build and lifecycle commands serially with respect to another invocation. `-j3` parallelizes independent components inside one build. Component compilers remain incremental; unchanged bundle contents are not re-signed. Library bytes, static resources and entitlements participate in packaging invalidation. A failing component or test returns a nonzero exit status. `make run` and `make debug` check for pending audio and stop an idle dev session before rebuilding; they refuse to stop an active recording or an unresponsive daemon. Direct packaging still refuses to replace an active bundle. Installed builds can remain running while a new build is prepared.

`make run` uses the dev bundle and data in the checkout with a temporary LaunchAgent, then stops that agent when the GUI exits. The release install and its data are separate. Avoid opening the release app while using the dev profile if you want to keep their settings and models distinct.

The shell entry points remain wrappers. `scripts/install.sh` requires an already packaged artifact; `make PROFILE=release install` builds it first. `make daemon`, `make app`, and `make voz` build individual components; use `make all` before running the integrated app.

## Install for normal use

```sh
make PROFILE=release -j3 all
make PROFILE=release test
make PROFILE=release install
open "$HOME/Applications/Saxon.app"
```

Installation is per user and needs no sudo. It does not download models, record audio, prompt for Accessibility, or reset TCC. The service can load an existing selected model if warm mode is already enabled. Existing retention settings still govern normal daemon operation.

For development, use `make run`; frequent GUI changes do not require reinstalling. The stable dev bundle identifier and engine bundle keep GUI-only changes from changing the engine's ad-hoc signature. Changing engine bytes with ad-hoc signing still changes its permission identity. The dev profile is project-local and intentionally cannot be installed into `~/Applications`; `make PROFILE=dev install` directs you to `make run`.

## Locations and ownership

Replace `Saxon` with `Saxon Dev` for development unless a row specifies otherwise.

| Content | Release location |
| --- | --- |
| Built application | `build/release/Saxon.app` (dev: `build/dev/Saxon Dev.app`) |
| Installed application | `~/Applications/Saxon.app` |
| Daemon, CLI, Voz executables | `Contents/Helpers/Saxon Engine.app/Contents/MacOS/` inside the app |
| Whisper/GGML and Swift compatibility dylibs | Engine `Contents/Frameworks/`; no dependency on the checkout at runtime |
| Voz SDK static resources | Engine `Contents/Resources/*.bundle` |
| App icon | Main app and nested Engine app `Contents/Resources/AppIcon.icns` |
| GIFs and configuration template | Main app `Contents/Resources/` |
| User configuration | `~/Library/Application Support/Saxon/config.json` |
| History database / retained recordings | `~/Library/Application Support/Saxon/history.db` and `audio/` |
| Whisper / Voz models | `~/Library/Application Support/Saxon/models/` and `models/voz/` |
| SwiftUI preferences | UserDefaults `com.saxon.app` (dev: `com.saxon.dev`) |
| Regenerable cache | `~/Library/Caches/Saxon/`; SwiftPM compilation/download caches stay under `build/swiftpm/` |
| Logs | `~/Library/Logs/Saxon/daemon.log`; direct dev GUI output is `Saxon Dev/app.log` |
| Runtime socket | `/tmp/saxon-UID-release/daemon.sock` (dev suffix: `dev`) in a private directory |
| LaunchAgent | `~/Library/LaunchAgents/com.saxon.dictation.plist` (dev: `com.saxon.dev.dictation.plist`) |
| CLI symlink | `~/bin/saxdictationctl` (dev: `~/bin/saxdictationctl-dev`) |

`UID` is your numeric user ID. Custom model/database/helper paths are preserved. Externally selected data and shared legacy caches are never purged. `SAXDICTATIOND_SOCKET` can override the client's endpoint for fixture/debug use; keep app and daemon endpoints aligned. `SAXON_BUILD_ROOT` relocates the build tree. Do not use it to point at a directory containing persistent data.

The app is self-contained except for system frameworks, downloaded models and the optional FFmpeg backend. The standalone packaged `voz` command honors `SAXON_VOZ_CACHE_ROOT`; set it to the profile's `models/voz` directory to share that model. Without an override, the upstream CLI/SDK legacy cache is used.

## Models

Download Whisper models from Settings → Models using the button beside each missing model, then select and load the one you want. The download is saved into the model folder shown in the Storage section. Voz has its own download button under Local Engine. For command-line setup, the Whisper downloader is also available:

```sh
PROFILE=release ./scripts/download-model.sh ggml-small.bin
~/bin/saxdictationctl select-model 'Whisper Small'
```

The downloader publishes only a complete HTTP-successful file and refuses to overwrite existing models. It does not run during builds or installation. Existing model symlinks remain valid while their source files exist. The new installer does not automatically create symlinks to a developer's Whisper checkout. To reuse other models, set `whisper.model_dir` explicitly or add individual symlinks without replacing existing files.

## Signing and permissions

Main IDs are `com.saxon.dev` / `com.saxon.app`; engine IDs are `com.saxon.dev.engine` / `com.saxon.engine`. Executables are signed inside out, and installation verifies the complete signature before replacing anything. Dev executables carry `get-task-allow` for debugging; release executables do not. Certificate-signed release builds enable hardened runtime. The engine declares microphone and optional CLI Apple Events usage, with matching audio-input/automation entitlements. The main app also has a microphone purpose string for macOS responsibility attribution.

Default builds are ad-hoc signed. **A stable app name alone does not preserve permissions when its signing requirement changes.** A changed ad-hoc engine build may leave a checked entry for the old binary. Ordinary relaunches and identical reinstalls neither change that signature nor request permissions. For continued engine development, use the same certificate-backed signing identity every time:

```sh
security find-identity -v -p codesigning
SAXON_SIGNING_IDENTITY='certificate name or SHA-1' make all
```

Reinstall verifies both bundles and retains the existing executable files when their signed bundle hashes match. Its output identifies the engine that needs typing permission and reports whether that engine's designated requirement changed. It also unregisters the selected profile's packaged and intermediate GUI build copies from LaunchServices before registering the installed bundle. This does not remove entries from macOS privacy settings or reset permissions. Build products remain on disk for incremental compilation; the `~/bin` CLI is a symlink into the installed engine, not a separate installation. Use `make PROFILE=release diagnose` (or `PROFILE=dev`) to see the actual paths and live permission result. Repeated identical reinstalls cannot repair a denied grant.

Moving from the old loose `saxdictationd` installation to the engine bundle, changing signing identities, or switching dev/release profiles can require one new grant. No script can transfer an old grant to new code. This machine had no valid code-signing identity during validation, so certificate-backed permission continuity remains untested. Apple's [code-signing requirements](https://developer.apple.com/documentation/technotes/tn3127-inside-code-signing-requirements) explain how code identity controls access to privacy-protected resources.

| Permission | Needed by / behavior |
| --- | --- |
| Microphone | Engine queries `AVCaptureDevice` silently. General settings can request the first-time prompt or open Microphone settings after denial. After responding to the prompt, start recording again. |
| Accessibility / Device Control and Data Access | Engine for Paste When Done or Type as You Go; live event-posting check runs in the daemon, silently, before use; grant it in System Settings |
| Screen Recording | Not used; pointer animation and offscreen GUI tests do not capture the screen |
| Automation | Not required for dictation paste; both GUI and CLI ask the engine to post the paste shortcut |
| Files and Folders / Full Disk Access | No blanket grant required for the default owned Library paths; custom protected paths can be denied by macOS |
| Contacts, email, browsing history | No corresponding APIs or requested permissions; macOS's broad Accessibility description is not a list of Saxon features |

On first launch, Saxon opens a setup guide that checks the Engine and walks through microphone access, the built-in microphone key, transcription readiness and text delivery. The keyboard step can test the microphone key press and release without starting a recording. Choose **Set Up Later** to close the guide; it will return on the next launch until **Finish Setup** is selected. Reopen it from General settings at any time.

Voz processes audio received from the daemon; granting `vozd` Accessibility does not authorize daemon typing or paste shortcuts. The preserved caret/text-field tracking code is dormant in pointer mode and does not request access at launch. Without the grant, Copy to Clipboard still works; Paste When Done and Type as You Go need the grant. General settings opens the relevant privacy pane, then Saxon refreshes the permission status when you return.

If the engine is missing or still denied, expand **Saxon Engine is listed but still denied?** in General settings and use **Show Saxon Engine in Finder**. Remove a stale old entry with **−** and add the current engine with **+**. Existing unrelated permission entries are never changed. `make diagnose` uses signatures and public typing/microphone permission checks; protected TCC databases are neither opened nor edited. `lsregister` handles LaunchServices registration only, not permissions.

For an intentional dev onboarding test, `make reset-permissions` asks you to type `RESET dev permissions`. Supported `SERVICE` values are `Accessibility`, `Microphone`, `ScreenCapture`, and `AppleEvents`. It calls bundle-scoped `tccutil reset` for the two dev bundle IDs, propagates errors, and never uses `All` or sudo. This resets decisions; it does not grant access or guarantee removal of every legacy display entry. See Apple's [supported privacy reset procedure](https://developer.apple.com/documentation/xcode/resetting-access-to-protected-resources-in-macos). To test production first-run permissions, use a separate macOS user account instead of resetting your daily account.

Distribution requires `PROFILE=release SAXON_DISTRIBUTION=1 SAXON_SIGNING_IDENTITY='Developer ID Application: …' make all`. This enforces certificate signing but does **not** notarize, staple, or publish the app. Those release steps and validation on a second Mac remain necessary before distribution.

## Upgrade, cleanup and recovery

Configuration migration v0→v1 keeps a byte-exact `config.pre-v1.json` backup, preserves unknown/custom values, and sets profile-owned socket/log/cache paths. A known legacy helper path switches to the bundled helper. Release migration copies only Voz's legacy SDK subtree into the managed model directory when appropriate; the source remains intact. Existing custom cache paths are retained. SQLite uses transactional `PRAGMA user_version=1` migration to add the audio column without discarding history. Future config/database versions are refused, not downgraded. Configuration updates use a private, fsynced temporary file and atomic rename.

Install stages and verifies the app before stopping anything. Recording, pending audio, inference/model loading and Voz downloads block installation or removal. An unresponsive daemon must be diagnosed before normal lifecycle commands will stop it. The installer replaces only its known executable paths, unregisters on removal, cleans known old launch-agent labels and loose binaries, and leaves unknown legacy files alone. An install failure restores the previous app/config/plist when present; a `.previous.app` left by an interrupted transaction is deliberately retained for inspection. Cleanup errors return failure even if the new bundle has already been installed.

`make uninstall PROFILE=release` presents three separate choices: remove the application and helpers, delete user data, and delete downloaded models. By default it removes only the app and keeps the data and models. User data includes configuration, transcription history, saved recordings, preferences, caches and logs. Models are kept separately under `~/Library/Application Support/Saxon/models/`, so the data choice and model choice can be made independently. The app choice also removes the LaunchAgent and CLI link. The same options can be passed directly: `make uninstall PROFILE=release ARGS="--remove-app --delete-user-data --delete-models"`. For a one-step complete removal, `make purge PROFILE=release` requires typing `DELETE Saxon`; dev reset requires `DELETE Saxon Dev`. Noninteractive purge must supply that exact phrase through `CONFIRM`. Dev project data can also be selectively removed with `PROFILE=dev ./scripts/uninstall.sh`, which removes the `build/dev` app by default and prompts before deleting dev data/models. `make clean` affects build output only. A private runtime directory/lock may remain until reboot so concurrent lifecycle commands cannot acquire different locks. External/custom model and database paths and macOS TCC decisions are preserved.

The app also provides **Settings → General → Uninstall Saxon…** at the bottom of the tab. Choose Standard or Complete, review the full path list, then confirm with the destructive button. Standard removes the app bundle and engine helpers, current and legacy LaunchAgents, the owned CLI link, Saxon's F5 rule and asset, LaunchServices registrations, cache, logs, saved window state and runtime files. It keeps the managed Application Support folder (configuration, history database, retained recordings, Whisper and Voz models) and both app preference domains. Complete removes those user data and preference locations too. The sheet lists the exact profile paths before deletion; external/custom model or history paths are preserved. Karabiner's unrelated rules, Karabiner itself and its virtual HID driver are preserved. Before editing its JSON, Saxon backs up both `~/.config/karabiner/karabiner.json` and its own asset beside each file. It asks `tccutil` to reset the app, engine and CLI permission entries where supported, then reports the result; macOS may retain grants, so check System Settings → Privacy & Security → Microphone, Accessibility / Device Control and Data Access, and Automation after uninstalling. The app never edits the TCC database directly.

Diagnostics avoid API keys, config dumps, transcription text and audio. Daemon capture diagnostics include timing/device/health metadata. Logs rotate at workflow-managed startup above 10 MiB, retaining three previous files; rotation is not continuous during a long-running process. The configured cloud key remains in the private config file (mode 0600); migrating secrets to Keychain is outside this change.

## Tests and limits

`make test` uses real signed packaged executables and temporary homes, sockets, databases, models and preferences. It exercises schema upgrades, restart persistence, duplicate daemon rejection, unrelated-file preservation, rollback, malformed/future-version rejection, purge confirmation and complete process cleanup. No test alters the daily installation or real history. Test reports and GUI PNGs are in `build/PROFILE/test-results/`; a failed test exits nonzero, and unexecuted permission/GUI tests are labeled as such.

`make test-speech` accepts `SAXON_SPEECH_FIXTURE=/path/to/mono-16-bit.wav` and `SAXON_VOZ_CACHE_ROOT=/path/to/existing/cache`. Its first eight seconds go through both packaged `vozd` and the C++ engine adapter. It reads existing models and does not use the microphone, keyboard injection or cloud services.

Live microphone capture, actual typing into another app, granting/revoking TCC, certificate-backed permission persistence, interactive LLDB attachment, notarization and cross-machine upgrades need manual validation. The automated permission suite mocks typing and microphone grant/deny/restricted/undetermined transitions; fixture reinstall verifies unchanged engine bytes and the same observed live verdict, not that macOS has granted access. A clean fixture data directory is not a clean TCC state: use a separate macOS account for that test.
