# Workflow audit — 2026-10-08

The implemented commands and ownership rules are documented in
[Installation and development](installation.md). Validation ran on Apple Silicon,
macOS 27.0.1, Apple Swift 6.4, CMake 4.4.3 and Python 3.14.7. The repository's
existing staged work and old `voz/.build` tree were retained. No daily installation
was replaced, no real history was deleted, and no TCC permission reset was run.

## Findings addressed

- `make all` omitted Voz and did not produce a self-contained runtime. It now
  orders all component builds before packaging, bundles both Voz executables,
  SwiftPM resources and the non-system dylib closure, relocates library paths,
  signs nested code inside out, and verifies the result. Dependency resolution
  is explicit; compilation and unchanged packaging are incremental.
- Builds used inconsistent paths and permission identities. Dev and release now
  have separate app/engine IDs, profiles, preferences, sockets and data roots.
  The engine is an embedded app with purpose strings and entitlements. GUI-only
  resource changes leave its ad-hoc bytes and requirement unchanged.
- The C++ deployment target inherited the build machine's macOS version.
  It now targets 15.0; packaging examines the binaries and raises the bundle's
  declared minimum for dependencies. This machine's Whisper dylibs require 26.0,
  so both resulting apps correctly declare macOS 26.0 as their minimum.
- Installation could leave stale daemons/helpers or partially replaced files.
  The new installer stages and verifies first, refuses pending work, tracks exact
  executable paths, handles known old launch-agent labels, uses atomic CLI
  replacement and restores the prior app/config/plist after install failure.
  Normal uninstall preserves data; purge and dev reset require explicit phrases.
- A second daemon could steal the first daemon's socket. An exclusive owned lock
  and live-socket check now reject duplicate startup without disrupting it.
- Configuration writes were non-atomic and escaped strings/empty objects could
  become corrupt. Writes are now private, validated, fsynced and renamed;
  regression tests cover repeated quoted/control-character values and paths.
  Config v1 and transactional SQLite v1 migrations preserve existing records and
  reject unsupported future versions.
- Permission checks relied on stale results and broad UI descriptions obscured
  ownership. Typing checks run in the event-posting daemon, without startup
  prompts. Microphone state is read through AVFoundation; capture distinguishes
  authorized, denied, restricted and undetermined states. Only an explicit
  recording start can request an undetermined microphone grant. Supported dev
  resets use service-specific, bundle-scoped `tccutil`, never TCC database edits.
- CLI stop could paste a transcript already delivered by typing mode. It now
  honors the daemon's delivery marker. Streaming injection errors emit valid JSON.
- Diagnostic output now has profile-owned locations and startup rotation.
  The diagnostic command omits keys, config contents, audio and transcripts.
  Model downloads use temporary files, propagate HTTP errors and refuse overwrite.

## Executed validation

| Check | Result |
| --- | --- |
| Fresh dev and release builds, complete bundles | Passed |
| `make clean` followed by a full dev rebuild | Passed; build products only |
| `make test` / `make PROFILE=release test` | 15/15 C++ tests per profile, Swift IPC/AppState tests, fixture lifecycle tests passed |
| Install, migration, restart, reinstall and uninstall | Passed against real packaged binaries in temporary homes |
| Configuration, SQLite history, models, audio and preferences preservation | Passed, including future/malformed version refusal and rollback |
| Legacy loose binaries and Voz cache migration | Passed in release fixtures; unrelated files and shared source cache retained |
| Permission transitions | Mocked typing and microphone policy tests passed; no OS grants changed |
| `make test-gui` | Models, General and Appearance rendered; daemon connection, model inventory, Voz availability and GIF resources verified |
| `make test-launchd` | Unique test agent bootstrapped, restarted with a new PID, booted out; no helper/daemon survived |
| `make test-speech` | Eight seconds of cached sample audio produced 21 words through both packaged vozd and the C++ bridge |
| `make test-build` | No-op executables unchanged; GUI-only engine identity unchanged; deliberate invalid-signing failure propagated and preserved the prior valid app |
| Code signatures and entitlements | Both bundles passed deep/strict verification; dev debugger entitlement present and absent in release; engine audio/automation entitlements present |
| LLDB | Swift and C++ executables loaded; source symbols resolved without launching or attaching |
| Script syntax and scoped diff whitespace checks | Passed for the changed workflow files |

JSON reports and GUI images are under `build/dev/test-results/` and
`build/release/test-results/`. Test reports distinguish executed checks from
unexecuted ones and return failure to Make. Tests use synthetic history and
configuration; speech testing uses the included sample and an existing cached
model, without recording or injecting keystrokes.

## Remaining manual validation and limits

- `security find-identity` reported **zero valid code-signing identities**.
  Certificate-backed builds, continuity of a real grant across changed engine
  builds, notarization, stapling and Gatekeeper distribution were not tested.
  Ad-hoc signing cannot preserve a grant across arbitrary changed engine bytes.
- Actual microphone capture, granting/revoking TCC, typing into another app,
  Automation paste and live installed LaunchServices registration were not
  exercised. Automated fixtures deliberately avoid changing the daily app's
  registration or permissions. Test these after your chosen installation, using
  the engine shown by **Show Engine**, and use a separate macOS account for a
  genuinely fresh TCC state. Checked legacy entries cannot be transferred by code.
- `make run` and interactive LLDB sessions are provided but were not exercised
  against the real dev data directory. Their GUI/daemon/launchd components were
  exercised separately with fixtures. Interactive debugger attach can require
  macOS Developer Tools authorization.
- Intel, macOS 15–26, certificate-signed deployment and cross-machine upgrades
  remain untested. Rebuild external Whisper for an older deployment target before
  claiming that target. The inspected Whisper build embeds its Metal resources;
  an external build without embedded resources needs its resource arrangement
  validated separately. Optional external FFmpeg and network model downloads
  were not exercised in this audit.
- Log rotation occurs at workflow-managed startup, not continuously. Cloud keys
  remain in private config files; this change does not migrate them to Keychain.
  External/custom data paths and shared SDK caches are intentionally outside purge.
- Xcode emitted an unrelated CoreSimulator version warning while its macOS build
  succeeded. The pre-existing `.todo` has whitespace errors; the scoped check on
  workflow changes passes and that unrelated file was left alone.
