# Troubleshooting

Commands below use an installed release profile. For development use
`~/bin/saxdictationctl-dev`, the `Saxon Dev` directories, and the
`com.saxon.dev.dictation` label. `make diagnose` defaults to development;
use `make PROFILE=release diagnose` for your daily installation.

## Whisper typing crashes before recording starts

The 2026-10-09 fix corrects a null-pointer dereference in
`WhisperEngine::startStreaming`: the temporary owner was read after transferring
its state. This affected Whisper typing startup; Voz used a different path.
launchd could restart the daemon immediately, making the connection error vanish.
Build and reinstall the corrected release with `make PROFILE=release reinstall`.

The real-model regression starts, stops, restarts and unloads Whisper without
microphone capture or keyboard injection. To include it in the daemon tests,
configure an existing model (no download is performed):

```sh
./scripts/build.sh -DSAXON_TEST_WHISPER_MODEL=/absolute/path/to/ggml-medium.bin
ctest --test-dir build/dev/daemon --output-on-failure
```

Leave `SAXON_TEST_WHISPER_MODEL` empty to omit this model-dependent check.

## Start with the running process

```sh
make PROFILE=release diagnose
~/bin/saxdictationctl status
launchctl print "gui/$(id -u)/com.saxon.dictation"
tail -n 100 "$HOME/Library/Logs/Saxon/daemon.log"
```

Check the profile, executable path, code-signing requirement and live typing
verdict before changing privacy settings. Logs contain operational metadata;
do not share config.json, transcripts or retained audio when reporting a bug.
A status `pid` identifies the responding daemon. The socket is
`/tmp/saxon-UID-release/daemon.sock`, where UID is `id -u`.

If the installed agent is absent, run `make PROFILE=release reinstall`. It builds,
verifies and restarts the complete bundle while preserving data. The installer
refuses an active recording, pending audio, model load or transcription. Finish
or discard that work first. If the daemon is unresponsive, inspect its log before
manually stopping it: pending audio is in memory.

Do not delete a live socket or kill every process with a matching name. A second
daemon now fails without unlinking the first daemon's socket. `make uninstall`
stops only the selected profile's known executable paths and launch agents.

## Missing models or helper

`make all` includes Whisper support and Voz. `make voz` alone builds only that
component and does not assemble an app. Check the packaged helper through
`make diagnose` and Models → Recognizer. Installation never downloads models.
`~/bin/saxdictationctl list-models` reports Whisper inventory; Voz has a separate
model download control. Existing symlinks are preserved; inspect a missing
model's exact path instead of deleting the entire model directory.

```sh
PROFILE=release ./scripts/download-model.sh ggml-small.bin
make test-speech   # Existing cached Voz model and sample audio, no microphone
```

If a dependency is missing at build time, configure `WHISPER_ROOT` through
`scripts/build.sh` for the same profile. Built apps contain the required
Whisper/GGML dylibs. Swift 6.2+ is required by the pinned Voz SDK; inspect
`xcrun swift --version` with the same `DEVELOPER_DIR` used for the build.

## Microphone access or empty audio

Microphone access belongs to the recording engine. Open System Settings →
Privacy & Security → Microphone and inspect the engine/app reported by macOS.
The purpose string describes recording only when dictation starts. An old
ad-hoc-signed executable's checked entry may not authorize a replacement build.
See [signing and permissions](installation.md#signing-and-permissions).

Capture requires no loaded model. `start-recording` followed by `stop-capture`
keeps pending audio for later `transcribe-recording` or `discard-recording`.
These commands use the microphone and are manual tests, unlike `make test`.
Errors remain visible in the app. A permission/device error or zero samples is
not proof of a model problem.

Use the default Core Audio backend. Select a physical microphone explicitly if
the system default is a virtual device or produces silence. `list-audio-devices`
and `set-input-device <id>` use stable device identifiers. FFmpeg is an optional
fallback; verify its configured path and device selection separately. Start
through `make run` or the installed GUI-session LaunchAgent for consistent
permission attribution. Do not rely on old direct/nohup recipes.

## Microphone Startup Seems Slow

Capture timing is collected automatically during ordinary dictation. After a
recording, inspect the `capture_diagnostics` object in:

```bash
~/bin/saxdictationctl status
```

`backend_start_ms` measures the daemon's capture request through backend startup;
`first_audio_ms` measures that same request through the first received PCM
buffer. Compare `first_audio_ms` across the first recording after an idle period
and recordings made close together; `idle_before_start_ms` records how long
Saxon was idle between attempts. A missing `first_audio_ms` is `null`, meaning audio
has not arrived, rather than an instant start. The latest measurements remain
available after transcription or discard until another recording starts.

The daemon also writes `[audio_capture]` JSON lines to its standard error output
when capture health changes, including a final summary on stop. These work with
normal logging; `--debug` is not required. The daemon checks health every 100 ms
without creating a separate capture or keeping the mic open while idle. Logs
contain timing, device selection, health, and sample counts, not audio or text.

`waiting_for_audio` is distinct from `streaming`. A stream that stops delivering
buffers for two seconds becomes `stalled`, and becomes `streaming` if buffers
resume. Quiet audio does not cause a stall. `last_audio_age_ms` and
`max_audio_gap_ms` help identify a device that stopped delivering data. Detection
does not restart capture or throw away a recording; stop normally to preserve
the samples already collected.

These timings exclude model loading and inference, which happen after capture.
They also exclude menu-bar polling delay: an animation can appear later than
the actual start of audio. Use the timings to evaluate whether keeping the
selected microphone open between recordings would help. Microphone keep-warm
is not enabled by these diagnostics; **Keep Model Warm** is a separate setting.


## Model Loading Appears Stuck

The popover shows a spinner and an elapsed counter while a model loads. The counter
separates a slow load from a hung one:

- **Counter still climbing** — the daemon is working. A 2.9 GB model maps from disk on
  first load, which can take a while. Nothing is wrong.
- **"The daemon is still loading … after 2m"** — the app stopped waiting at 120 seconds,
  but the daemon is still loading. Wait, or use **Restart** if it never finishes.
- **"Loading … failed"** — the daemon refused or could not read the model. The message
  carries the reason, such as `No model file at …` for a model that was never downloaded
  or whose symlink dangles.
- **"did not respond within 15s"** — the daemon is not answering at all, not just slow
  to load. Check `saxdictationctl status` and the daemon log; **Restart** clears a wedged one.

Every request carries a deadline, so a daemon that stops responding can no longer leave
the interface waiting forever.

## Typing permission after an update

Saxon checks typing access silently at startup and while running. **Grant Access**
is an explicit action in General settings; **Check Again** refreshes immediately.
Grant the exact engine bundle reported by the running daemon; an old loose executable or the other profile is a different code identity. Use **Show Engine** to locate the owning engine app for the connected daemon. Enable it in System Settings → Privacy & Security → Device
Control and Data Access (called Accessibility on older macOS versions).

**Permission Details** shows the daemon's live event-posting authorization and
executable path. The live check uses `IOHIDCheckAccess`, since the older
Accessibility and event-posting preflight checks can retain stale results in a
running process. `~/bin/saxdictationctl permissions` prints this same verdict without
prompting. The check runs in `saxdictationd`, the process that posts keystrokes;
granting access to `vozd` cannot grant typing access to the daemon.

Development builds use ad-hoc signatures. macOS identifies code by its signing
requirement, not just the displayed app name; an ad-hoc requirement is tied to a
specific build ([Apple's code-signing requirements](https://developer.apple.com/documentation/technotes/tn3127-inside-code-signing-requirements)).
After rebuilding, an old checked entry can remain visible without authorizing
the replacement binary. **Toggling that entry may preserve its old signing
requirement.** Remove the stale entry with **−**, use **+** to add the
engine app shown by **Show Engine**, enable it, and choose **Check Again**.
If necessary, use **Restart Daemon and Check** when idle. Do not reset all apps'
permissions. Ordinary relaunches of an unchanged build do not request a new grant.

For repeated development builds, set `SAXON_SIGNING_IDENTITY` to an existing
certificate-backed signing identity for both builds (see [Installation](installation.md)).
Changing from ad-hoc signing to that identity requires one fresh grant; later
builds signed with the same identity can match it.

## Animation preferences

Settings → Appearance has independent **Show pointer animation** and **Animate
menu bar icon** switches. Both are saved and take effect immediately. The pointer
animation follows the mouse while recording or transcribing, sits on its right
(left at the display edge), and requires no Accessibility permission. Turning
off menu bar animation keeps a static status icon.

The caret/text-field tracking implementation remains in `CursorOverlayManager`
for future use; the active placement is currently `.pointer`.

## Empty Models tab

Refresh or reopen Models. Inventory errors appear in the tab with a Retry action;
the last successfully read list stays visible. Earlier builds failed to decode
the daemon's scalar `output_mode` status field and skipped model discovery even
when `saxdictationctl list-models` reported the models correctly. Rebuild and
install both the app and daemon to pick up the schema fix.

## Voz returns only the first word

Older daemon builds could read the first word's timestamp entry instead of the
complete transcript when the helper returned word metadata before its top-level
`text` field. The daemon now parses those fields by their JSON structure, so key
order does not truncate the result. Rebuild and install the daemon to get this fix.

With **Copy When Done**, the app copies the complete successful transcription to
the clipboard and keeps it in History. **Paste automatically after copying** in
General Settings sends ⌘V to the focused app after the copy; it needs the Saxon
Engine's Accessibility permission. Without that permission, the text remains on
the clipboard and Saxon reports the paste failure. Selecting Voz uses Voz even
if a saved Whisper model remains visible in the Models tab; that selection is
retained for switching back to Whisper.

## Keyboard shortcut copies but does not paste

The CLI's `stop` command copies the transcription, then asks the running daemon
to send ⌘V through `paste_clipboard`. This uses the same engine Accessibility
grant as the GUI. Older clients used AppleScript/System Events instead, so a
granted engine could coexist with a failing hotkey paste. If manual ⌘V works but
the hotkey does not, rebuild the client with:

```sh
cmake --build build/dev/daemon --target saxdictationctl
```

`scripts/dev-ctl` uses that development build product directly. A CLI-only fix
therefore does not require replacing or re-signing the running engine app.
`./scripts/dev-ctl permissions` checks the engine's current grant. If the daemon
refuses the paste request, `stop` exits with an error and leaves the transcription
on the clipboard for manual paste.
