# Saxon

Local-first macOS dictation using whisper.cpp, FFmpeg, a C++ daemon, and a SwiftUI menu-bar application.

## Overview

`saxdictationd` is a local daemon that manages Whisper inference, audio capture, and transcription history. A lightweight SwiftUI menu-bar app communicates with it over a Unix domain socket. No cloud services. No network exposure.

## Prerequisites

- macOS 14+ (Apple Silicon preferred)
- CMake >= 3.20
- C++20 compiler (clang++)
- FFmpeg
- A locally built whisper.cpp checkout or install prefix (defaults to `~/whisper.cpp`)
- SQLite3
- Xcode 15+ (for the menu-bar app)

## Quick Start

```bash
make all
make test
./scripts/install.sh
~/bin/saxdictationctl load-model 'Whisper Medium'
~/bin/saxdictationctl warm on
~/bin/saxdictationctl status
open "$HOME/Applications/Saxon.app"
```

Use `load-model tiny` if only `ggml-tiny.bin` is available. Installation reuses downloaded models from `~/whisper.cpp/models` by symlink; set `WHISPER_MODEL_DIR` to use another directory.

`make all` builds the daemon and CLI in `build/daemon` and the locally ad-hoc signed app in `build/xcode`. The app build detects Xcode or Xcode-beta without changing the global developer directory. For a different whisper.cpp location, run `./scripts/build.sh -DWHISPER_ROOT=/path/to/whisper.cpp` before `make all`.

The menu-bar item stays deliberately shallow: live status, the record control, warm mode, and recent transcriptions. Everything else — model selection, model management, language, audio, and history — lives in the settings window, opened from the popover with the app symbol. Recent transcriptions offer a **Copy** context-menu action. The CLI's `start`/`stop` commands support hold-to-talk bindings and paste the result into the focused app. See [Installation](docs/installation.md) for permissions and paths.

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

Most Settings fields currently save UI preferences only. Five settings reach the daemon: model selection, the maximum number of models allowed to stay on disk, the history retention policy, the microphone to record from, and warm mode. Automatic inactivity polling is not yet implemented.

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

## Documentation

- [Architecture](docs/architecture.md)
- [IPC Protocol](docs/ipc.md)
- [Installation](docs/installation.md)
- [Troubleshooting](docs/troubleshooting.md)
- [macOS Audio Notes](docs/macos-audio-notes.md)

## License

MIT
