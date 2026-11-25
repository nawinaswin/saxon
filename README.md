# Saxon

Local-first macOS dictation using whisper.cpp, Core Audio, a C++ daemon, and a SwiftUI menu-bar application.

## Overview

`saxdictationd` is a local daemon that manages Whisper inference, audio capture, and transcription history. A lightweight SwiftUI menu-bar app communicates with it over a Unix domain socket. No network services are exposed, and nothing leaves the machine unless you turn on cloud transcription, which is off by default.

## Build, develop and install

Requirements: macOS 15+, Xcode with Swift 6.2+, CMake 3.20+, Python 3.9+, and a
built whisper.cpp checkout (default `~/whisper.cpp`). A dependency built for a newer
macOS raises the packaged app’s minimum OS version. FFmpeg is an optional
capture fallback. SwiftPM fetches pinned Voz dependencies on the first build.

```sh
make -j3 all       # C++, SwiftUI, Voz, libraries and resources in one signed bundle
make test         # Component, interoperability and isolated lifecycle tests
make run          # Development GUI + daemon, without installation
```

`PROFILE=dev` is the default. All Saxon development files stay in this checkout:

- App and helpers: `build/dev/Saxon Dev.app`
- Config, models, history, GUI preferences: `.local/dev/data/`
- Logs, cache and socket: `.local/dev/{logs,cache,run}/`
- Command-line control: `./scripts/dev-ctl start` / `stop` / `permissions`

Use `make run` to launch the GUI and daemon together; quit the GUI to stop the
session. `make debug` starts LLDB. Quit before rebuilding. `make clean` removes
build products and preserves `.local`. To install the separate release app in
`~/Applications`, run `make PROFILE=release install`; use `make run` for the
project-local development app. For dev Accessibility, select
`build/dev/Saxon Dev.app/Contents/Helpers/Saxon Engine.app`.
Microphone and Accessibility grants are still stored by macOS, and cannot be
made project-local. Changed ad-hoc engine builds can still require a fresh grant.
Apple tooling may keep its own system caches; Saxon's runtime paths are local.

Whisper and Voz are both included by `make all`; models are downloaded explicitly
in Settings → Models or with `./scripts/download-model.sh ggml-small.bin`.
Existing model files and settings survive reinstalls. No automatic TCC reset runs
on build, install, uninstall or launch. Rebuilding an ad-hoc-signed engine can
require a new permission grant; use a consistent certificate-backed identity for
continued engine development.

See [the macOS workflow](docs/installation.md) for the complete command table,
LLDB debugging, profile paths, signing, permission repair, migrations, GUI/speech
tests and the differences between clean, uninstall, dev reset and confirmed purge.
The [audit results](docs/workflow-audit.md) list executed checks and remaining limitations.

`make PROFILE=release uninstall` asks separately whether to remove the app,
delete user data (including transcription history and recordings), and delete
downloaded models. `make purge PROFILE=release` is the confirmed one-command
choice to delete all three. macOS privacy permission decisions are retained.

The menu-bar item stays deliberately shallow: live status, the record control, warm mode, and recent transcriptions. Everything else — model selection, model management, cloud transcription, language, audio, and history — lives in the settings window, opened from the popover with the app symbol. Recent transcriptions offer a **Copy** context-menu action. The CLI's `start`/`stop` commands support hold-to-talk bindings and paste the result into the focused app. See [Installation](docs/installation.md) for permissions and paths.

The delivery selector in the menu bar and **General → Dictation Output** offers
**Copy to Clipboard**, **Paste When Done**, and **Type as You Go**.

Microphone capture works without a loaded model, including while a model is loading or unloading. Stopping in the app keeps the audio in memory; it transcribes immediately when a model is ready, or offers **Transcribe** and **Discard** for later. One pending recording is retained until transcription succeeds or you discard it. Pending audio is lost when the daemon exits.

The CLI exposes the same independent operations:

```bash
~/bin/saxdictationctl start-recording
~/bin/saxdictationctl stop-capture
~/bin/saxdictationctl load-model tiny
~/bin/saxdictationctl transcribe-recording
# Or discard the pending audio:
~/bin/saxdictationctl discard-recording
```

`stop` and `stop-recording` retain their combined stop-and-transcribe behavior. If no model is ready, they stop the microphone, report the model error, and keep the recording for `transcribe-recording`.

Settings that reach the daemon include model selection, the maximum number of models allowed to stay on disk, history retention, microphone selection, Keep Model Warm, the inactivity timeout, and every cloud transcription setting. Language and FFmpeg-path fields still save UI preferences only.

To build .dmg:

From the repo root, build the release app:
```bash
make PROFILE=release -j3 all
```
It should produce build/release/Saxon.app. Stage it with an Applications shortcut, then create a compressed DMG:
```bash
mkdir -p build/release/dmg-root
ditto build/release/Saxon.app build/release/dmg-root/Saxon.app
ln -sfn /Applications build/release/dmg-root/Applications
hdiutil create -volname Saxon \
  -srcfolder build/release/dmg-root \
  -ov -format UDZO \
  build/release/Saxon.dmg

```
The DMG will be at build/release/Saxon.dmg. For sharing outside your Mac, build with your Developer ID; the repo supports that signing step but doesn’t notarize or staple the DMG. The [distribution notes (line 128)](/Users/nashsak/repos/saxon/docs/installation.md:128) cover the signing configuration.

## Choosing a Model

Which model you use is a saved setting, not a loaded one. Pick one in the
**Models** tab and it is written to `model_management.selected_model` in the
config file, so it is still there after you quit the app or restart the daemon.
The popover opens showing that model instead of starting from nothing.

Whether the model is **loaded by Saxon** is a separate thing, shown on its
own row and by the status dot:

- **Green, Ready** — the selected model is loaded and ready to transcribe.
- **Amber, Model Not Loaded** — a model is selected but not resident. Nothing is
  wrong; it gets loaded the first time you dictate.
- **Red** — recording, or an error. **Orange** — loading or transcribing.

**Keep Model Warm** in the popover and General settings controls the same saved
preference. It loads and retains the selected local engine (Whisper or Voz),
including after a restart or engine switch. Voz must be downloaded first.
With **Automatic model memory management** enabled in **Settings → General**,
turning warmth off starts a fresh inactivity countdown (five minutes by default,
adjustable in Settings). After the countdown, an idle model is released.
The blue **Eject** link immediately releases the model and turns warmth off,
without changing the selection or deleting model files. The next dictation
loads the model again.

Automatic model memory management is on by default. Turn it off to keep loaded
Whisper and Voz models in memory across transcriptions, without idle or
memory-pressure unloading. The choice is saved across restarts. It does not load
a model by itself; Keep Model Warm still controls loading at startup. Manual
unloading, Eject, and switching models or engines still work. Turning automatic
management back on starts a fresh idle countdown and resumes pressure handling.

Warmth retains the model object; macOS can still page its memory out. With
automatic management enabled, Saxon releases idle models under memory pressure,
retaining the preference but waiting
for the next dictation or explicit load before loading again. Capture, inference,
and model operations are protected from automatic unloading. No synthetic audio,
periodic inference, or memory locking is used.

The same operations are available from the CLI:

```bash
~/bin/saxdictationctl select-model 'Whisper Medium'   # pick without loading
~/bin/saxdictationctl select-model none                # clear the choice
~/bin/saxdictationctl load-model 'Whisper Medium'      # pick and load
~/bin/saxdictationctl unload-model                     # free memory, keep the choice
~/bin/saxdictationctl warm on                          # load and retain the local engine
~/bin/saxdictationctl warm off                         # start the idle countdown
~/bin/saxdictationctl memory-management off            # disable automatic unloading
~/bin/saxdictationctl memory-management on             # resume automatic unloading
~/bin/saxdictationctl eject-model                      # release now and turn warmth off
~/bin/saxdictationctl inactivity-timeout 300            # persist an idle timeout in seconds
```

## Choosing a Microphone

The **Audio** tab in the settings window lists the microphones currently attached
and lets you pick one. **System Default** follows whatever macOS routes to, so it
changes by itself when you connect headphones; that is what the daemon uses
out of the box. Choosing a specific microphone instead pins it, so the built-in
microphone keeps being used even with a headset plugged in. The choice is saved
to `audio.input_device` in the config file and applies to the next recording.

The daemon stores a stable device identifier rather than a device index, so the
preference survives reboots and a change in the order devices are enumerated. An
identifier that no longer resolves is rejected with a clear message instead of
silently recording from a different microphone.

The same operations are available from the CLI:

```bash
~/bin/saxdictationctl list-audio-devices
~/bin/saxdictationctl set-input-device BuiltInMicrophoneDevice
~/bin/saxdictationctl set-input-device default
```

The **Audio** tab also has **Keep Mic Warm**. When enabled, Saxon keeps the
native microphone stream open between dictations and discards idle audio, which
can reduce the delay before the first samples arrive. The preference is off by
default and requires microphone access. macOS shows its microphone indicator
while the stream is open; Bluetooth headphones may stay in call audio mode and
use more power. Saxon retries after microphone device changes and capture stalls.

## Model Management

The **Models** tab in the settings window shows how many models are installed, how
many the catalog offers, the bytes the model directory occupies, the free space left
on that volume, and a per-model list with each file's size. **Maximum on disk**
defaults to 2; changing it is saved to `model_management.max_models_on_disk` in the
config file. Each installed model can be deleted from that list, which is how you
make room when you are over the limit — the limit cannot be set below the number of
models already installed.

The same operations are available from the CLI:

```bash
~/bin/saxdictationctl list-models
~/bin/saxdictationctl max-models 3
~/bin/saxdictationctl delete-model 'Whisper Medium'
```

## History and Retention

The **History** tab in the settings window lists every stored transcription as a
scrollable row showing the date, time, duration, and model, with the text collapsed
to two lines. Expand a row to read the full transcription and copy it, and delete
individual entries or clear the lot from the same tab.

Retention is enforced by the daemon and is set by one of two policies, whichever
you choose:

- **By time** — keep the newest N days (default 30).
- **By number of clippings** — keep the newest N entries (default 100).

Changing the policy takes effect immediately and removes the entries that fall
outside it. **Retain audio** is off by default; with it on, each new recording is
written to a WAV file beside the history database, and rows with audio show a
playback button. Deleting or pruning an entry deletes its audio file, so nothing is
left behind.

The same operations are available from the CLI:

```bash
~/bin/saxdictationctl get-retention
~/bin/saxdictationctl retention days 30
~/bin/saxdictationctl retention count 100 keep-audio
~/bin/saxdictationctl history 20
```

## Cloud Transcription

By default everything runs on your Mac: the daemon records the microphone and
transcribes it with whisper.cpp, and no recording leaves the machine. The **Cloud**
tab in the settings window can instead send the recording to a speech-to-text
provider over HTTPS and use what comes back.

**Switching between them** is a `Local` / `Cloud` control, in two places so it is
never more than one click away:

- At the top of the menu bar popover, which is where you are while dictating. A
  provider that is failing is exactly when you want to fall back without leaving
  the popover.
- At the top of the **Cloud** tab, alongside a line that says which engine the
  next recording will actually use, and why the other one is not available if it
  is not.

Both drive the same setting, so they cannot disagree. Switching is blocked while
a recording is in progress, since that would leave the recording and the chosen
engine disagreeing about who transcribes it.

In the **Cloud** tab you set:

- **Provider** — Groq, OpenAI, or Custom. All three speak the same
  OpenAI-compatible endpoint, so they differ only in where they live.
- **API key** — saved to the config file, which is where the daemon can read it.
- **Base URL** — leave it empty to use the provider's default endpoint, or point
  it at a proxy, a gateway, or a transcription server you run yourself. The URL
  should end at the API root (`https://api.groq.com/openai/v1`); the
  `/audio/transcriptions` path is appended for you.
- **Model** — the model asked for, plus the one used for long recordings and the
  length that switches between them.
- **Prompt** — words sent as context, which helps with names and jargon.
- **Test connection** — sends a tenth of a second of silence. It produces no
  text, but it checks the URL, the key, and the model name against the real
  provider, so a mistake shows up there instead of at the end of your next
  dictation.

The upload is done by the daemon over the system's networking stack. There is no
shell script, no `curl`, and no dependency outside macOS itself, and nothing runs
when you are not dictating.

Two things worth knowing before you turn it on:

- **The recording leaves your Mac**, and with it everything you say. Only turn
  this on when that is what you want.
- **The API key is stored as plain text** in the config file, the same as every
  other setting. Keep that file to yourself.

A ready provider replaces the local engine for dictation, so no local model has
to be selected or loaded. Switching back to `Local` goes straight to local
transcription, and turning the feature off altogether or removing the key stops
the daemon from holding a key at all.

The same operations are available from the CLI:

```bash
~/bin/saxdictationctl cloud status
~/bin/saxdictationctl cloud key gsk-...
~/bin/saxdictationctl cloud enable
~/bin/saxdictationctl cloud test
~/bin/saxdictationctl cloud provider custom https://my-gateway.internal/openai/v1
~/bin/saxdictationctl cloud model whisper-large-v3-turbo whisper-large-v3 600
~/bin/saxdictationctl cloud disable
~/bin/saxdictationctl cloud clear-key
```

## Documentation

- [Architecture](docs/architecture.md)
- [IPC Protocol](docs/ipc.md)
- [Installation](docs/installation.md)
- [Troubleshooting](docs/troubleshooting.md)
- [macOS Audio Notes](docs/macos-audio-notes.md)

## Credits

<a href="https://lordicon.com/">Icons by Lordicon.com</a>

## License

MIT
