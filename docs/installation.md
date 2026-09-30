# Installation

## Prerequisites

- macOS 14 or later, on Apple Silicon or Intel.
- Full Xcode 15 or later, including its command-line tools, for the SwiftUI app.
- CMake 3.20+, a C++20 compiler, FFmpeg, and SQLite3 development libraries.
- A locally built whisper.cpp checkout or install prefix, plus at least one downloaded GGML model.

The daemon build looks for whisper.cpp in `~/whisper.cpp`, including its Whisper/GGML headers and built `libwhisper` library. To use another location:

```bash
./scripts/build.sh -DWHISPER_ROOT=/path/to/whisper.cpp
```

This choice stays in the CMake cache for subsequent builds. The build uses the existing whisper.cpp library; it does not download or build that dependency. Keep its library files available after installation.

## Build and test

Run from the repository root:

```bash
make all
make test
```

`make all` produces `build/daemon/saxdictationd`, `build/daemon/saxdictationctl`, and `build/xcode/Build/Products/Release/Saxon.app`. The app is ad-hoc signed for local use without an Apple development team. `make test` runs the C++ tests with assertions enabled, including in Release builds.

The app build uses `DEVELOPER_DIR` when set; otherwise it detects `/Applications/Xcode.app` or `/Applications/Xcode-beta.app`. It does not change global `xcode-select` settings. `make daemon` and `make app` build the components separately.

## Install

```bash
./scripts/install.sh
```

Installation requires the built artifacts. It installs the daemon and CLI under `~/Applications/Saxon`, the app at `~/Applications/Saxon.app`, and a CLI copy at `~/bin/saxdictationctl`. It installs/restarts the LaunchAgent and waits for a successful status response.

Existing configuration and history are preserved under `~/Library/Application Support/Saxon`. The daemon log is `~/Library/Logs/saxdictationd.log`.

Available `ggml-tiny.bin`, `ggml-small.bin`, `ggml-medium.bin`, and `ggml-large-v3.bin` files are symlinked from `~/whisper.cpp/models` into the app's model directory without replacing existing files. To use another source:

```bash
WHISPER_MODEL_DIR=/path/to/models ./scripts/install.sh
```

Keep the source files in place because the installed model paths are symlinks. Installation does not download models.

## Start dictating

If `ggml-medium.bin` is available:

```bash
~/bin/saxdictationctl load-model 'Whisper Medium'
~/bin/saxdictationctl warm on
~/bin/saxdictationctl status
open "$HOME/Applications/Saxon.app"
```

Use `~/bin/saxdictationctl load-model tiny` as the smaller fallback when `ggml-tiny.bin` is available. `~/bin/saxdictationctl list-models` lists the daemon's built-in model names with their size on disk, plus how many models are installed and how much space they take.

The menu-bar popover records audio and displays recent transcriptions; right-click a preview to **Copy** its full text. Model selection, history with retention policy and playback, and the rest of the deeper settings live in the settings window, opened from the popover with the app symbol. The CLI supports `~/bin/saxdictationctl start` and `~/bin/saxdictationctl stop`; stopping transcribes, copies, and pastes into the focused application. The bindings in `launchd/dictation-karabiner.json` use these commands for hold-to-talk.

Allow microphone access when macOS requests it. CLI paste automation may also require Accessibility/Automation permission for the process invoking it. If capture fails, check the daemon log and **System Settings → Privacy & Security**. The example configuration uses `/opt/homebrew/bin/ffmpeg`; change `audio.ffmpeg_path` if FFmpeg is installed elsewhere.

> **Important — Starting the Daemon with Microphone Access:** macOS `avfoundation` audio device access requires the daemon process to remain in the user's GUI session. **Do not start the daemon with `nohup`** — use `./build/daemon/saxdictationd &` or `./build/daemon/saxdictationd & disown` instead. Starting with `nohup` detaches the process from the GUI session and breaks microphone capture (FFmpeg will record only ~0.5 seconds regardless of recording duration). See [macOS Audio Notes](macos-audio-notes.md) for details.

Most app Settings fields currently save local UI preferences only. Three settings reach the daemon: model selection, `model_management.max_models_on_disk`, and the history retention policy (`retention_mode`, `retention_days`, `retention_count`, `retain_audio`) — all of which are written back to `config.json` when you change them in the app or with `saxdictationctl`. The daemon reads only a subset of `config.json`, including the socket, FFmpeg, model-directory and database paths, input device, sample rate, language, warm mode, the model limit, and the retention policy; restart it after editing these values. Automatic inactivity polling is not yet implemented, so the timeout setting does not automatically unload the model.

## Uninstall

```bash
./scripts/uninstall.sh
```

This stops/removes the LaunchAgent and removes the installed daemon, app, and CLI. Configuration, models, history, and retained audio are retained.
