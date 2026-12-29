# Saxon

Local-first macOS dictation using whisper.cpp, Core Audio, a C++ daemon, and a SwiftUI menu-bar application.

## Overview

`saxdictationd` is a local daemon that manages speech recognition, audio capture, and transcription history. A lightweight SwiftUI menu-bar app communicates with it over a Unix domain socket. Audio stays on your Mac unless you enable cloud transcription. Builds, model downloads, and the Voz SDK's license usage signal can use the network; the Voz vendor says its signal contains no audio or transcript. See [Third-party notices](THIRD_PARTY_NOTICES.md) for the SDK terms.

## Build, develop and install

Requirements: macOS 15+, Apple's Swift 6.2+ toolchain and macOS SDK, CMake 3.20+, Python 3.9+, and a
built whisper.cpp checkout (default `~/whisper.cpp`). A dependency built for a newer
macOS raises the packaged app’s minimum OS version. FFmpeg is an optional
capture fallback. SwiftPM fetches pinned Voz dependencies on the first build.

```sh
make -j3 all       # C++, SwiftPM SwiftUI/Voz, libraries and resources in one signed bundle
make test         # Component, interoperability and isolated lifecycle tests
make run          # Development GUI + daemon, without installation
```

`PROFILE=dev` is the default, with `Saxon Dev.app`, separate preferences/data and
a separate daemon socket. `make run` and `make debug` verify the daemon is idle,
stop the previous dev session, then rebuild and launch. Direct package/build
commands still refuse to replace a running bundle. Normal GUI builds use SwiftPM's
optimized configuration; `make debug` opts into SwiftPM's debug configuration
for LLDB. For your normal installation:

```sh
make PROFILE=release install
open "$HOME/Applications/Saxon.app"
```

Whisper and Voz are both included by `make all`; models are downloaded explicitly
in Settings → Models or with `PROFILE=release ./scripts/download-model.sh ggml-small.bin`.
Existing model files and settings survive reinstalls. No automatic TCC reset runs
on build, install, uninstall or launch. Rebuilding an ad-hoc-signed engine can
require a new permission grant; use a consistent certificate-backed identity for
continued engine development.

See [the macOS workflow](docs/installation.md) for the complete command table,
LLDB debugging, profile paths, signing, permission repair, migrations, GUI/speech
tests and the differences between clean, uninstall, dev reset and confirmed purge.

The menu-bar item stays deliberately shallow: live status, the record control, warm mode, and recent transcriptions. Everything else — model selection, model management, cloud transcription, language, audio, and history — lives in the settings window, opened from the popover with the app symbol. Recent transcriptions offer a **Copy** context-menu action. The CLI's `start`/`stop` commands support hold-to-talk bindings and paste the result into the focused app. See [Installation](docs/installation.md) for permissions and paths.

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

Most Settings fields currently save UI preferences only. Settings that reach the daemon: model selection, the maximum number of models allowed to stay on disk, the history retention policy, the microphone to record from, warm mode, and every cloud transcription setting. Automatic inactivity polling is not yet implemented.

## Choosing a Model

Which model you use is a saved setting, not a loaded one. Pick one in the
**Models** tab and it is written to `model_management.selected_model` in the
config file, so it is still there after you quit the app or restart the daemon.
The popover opens showing that model instead of starting from nothing.

Whether the model is actually **in memory** is a separate thing, shown on its
own row and by the status dot:

- **Green, Ready** — the selected model is loaded and ready to transcribe.
- **Amber, Model Not Loaded** — a model is selected but not resident. Nothing is
  wrong; it gets loaded the first time you dictate.
- **Red** — recording, or an error. **Orange** — loading or transcribing.

Unloading frees memory and keeps your choice, and there is a **Load now** button
if you want it resident ahead of time. Warm mode goes further: it holds a model
at all times, so the daemon loads your saved selection when it starts and loads
it again when you switch to a different one.

The same operations are available from the CLI:

```bash
~/bin/saxdictationctl select-model 'Whisper Medium'   # pick without loading
~/bin/saxdictationctl select-model none                # clear the choice
~/bin/saxdictationctl load-model 'Whisper Medium'      # pick and load
~/bin/saxdictationctl unload-model                     # free memory, keep the choice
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
- [Third-party notices](THIRD_PARTY_NOTICES.md)


## Credits

- https://github.com/imaginalnika/xhisper
- https://github.com/drewburchfield/macos-mic-keepwarm
- <a href="https://lordicon.com/">Icons by Lordicon.com</a>

## License

Saxon-authored source is licensed under the MIT License. Voz and some build-time
dependencies have separate terms; see [Third-party notices](THIRD_PARTY_NOTICES.md).
