# Architecture

## Overview

Saxon is a local-first macOS dictation system consisting of three main components:

1. **saxdictationd** - A C++ daemon that manages Whisper inference, audio capture, and transcription history.
2. **Saxon (SwiftUI menu-bar app)** - A lightweight macOS menu-bar application that communicates with the daemon.
3. **launchd** - A macOS launch agent that manages the daemon lifecycle.

## Build and runtime layout

`make all` builds the C++ daemon/CLI, SwiftUI app and both SwiftPM Voz executables
before assembling a self-contained bundle. The nested `Saxon Engine.app` owns
microphone capture, event injection, helper executables, their dylibs and SDK
resource bundles. SwiftUI resources live in the main app. Libraries use relative
bundle paths, so runtime does not depend on the source checkout.

Development and release have separate bundle IDs, launch-agent labels, sockets,
preferences and data directories. `make run` uses the dev artifact directly and
a temporary GUI-session LaunchAgent. Persistent data never lives in the app or
build tree. See [Installation](installation.md) for authoritative locations,
versioned migrations, tests and lifecycle commands.

## Component Diagram

```
┌─────────────────────────────────────────────────────────────────────┐
│                         macOS System                                │
│                                                                     │
│  ┌─────────────┐    ┌─────────────┐    ┌─────────────────────────┐  │
│  │  Dictation   │    │ Karabiner-  │    │      SwiftUI Menu       │  │
│  │  Key/Button  │───▶│ Elements    │───▶│       Bar App           │  │
│  └─────────────┘    │ (external)  │    │                         │  │
│                     └─────────────┘    │  ┌───────────────────┐  │  │
│                                          │  │   DaemonClient    │  │  │
│  ┌──────────────────────────────────────┐│  │  (Unix Socket IPC)│  │  │
│  │        saxdictationd (daemon)        ││  └───────────────────┘  │  │
│  │                                      ││                         │  │
│  │  ┌──────────┐  ┌────────────────┐   ││  ┌───────────────────┐  │  │
│  │  │ FFmpeg   │  │ WhisperEngine  │   ││  │   AppState        │  │  │
│  │  │ (audio)  │─▶│  (whisper.cpp) │   ││  │  (UI state)       │  │  │
│  │  └──────────┘  └────────────────┘   ││  └───────────────────┘  │  │
│  │                                      ││                         │  │
##  ┌──────────┐  ┌────────────────┐   ││  ┌───────────────────┐  │  │
│  │   IPC    │  │ ModelManager   │   ││  │   HistoryView     │  │  │
│  │  Server   │  │ (warm/offload) │   ││  │  (history UI)     │  │  │
│  └──────────┘  └────────────────┘   ││  └───────────────────┘  │  │
│  │                                      ││                         │  │
│  │  ┌──────────┐  ┌────────────────┐   ││  ┌───────────────────┐  │  │
│  │  │ Cloud    │  │  HttpClient    │   ││  │ CloudTranscription│  │  │
│  │  │Transcriber│▶│ (CFNetwork,    │──┼──┼──▶  View (provider, │  │  │
│  │  │(optional) │  │  HTTPS out)    │   ││  │     key, endpoint) │  │  │
│  │  └──────────┘  └────────────────┘   ││  └───────────────────┘  │  │
│  │                                      ││                         │  │
│  │  ┌────────────────────────────────┐  ││                         │  │
│  │  │ TranscriptionStore (SQLite)    │  ││                         │  │
│  │  │  - history                     │  ││                         │  │
│  │  │  - search                      │  ││                         │  │
│  │  └────────────────────────────────┘  ││                         │  │
│  └──────────────────────────────────────┘│                         │  │
│                                          │                         │  │
│  ┌──────────────────────────────────────┐│                         │  │
│  │        launchd (LaunchAgent)         ││                         │  │
│  │  ~/Library/LaunchAgents/             ││                         │  │
│  │  com.saxon.dictation.plist           ││                         │  │
│  └──────────────────────────────────────┘│                         │  │
└──────────────────────────────────────────┴─────────────────────────┘  │
└─────────────────────────────────────────────────────────────────────┘
```

CloudTranscriber is off unless it is configured. When it is not, the recording
goes to WhisperEngine exactly as it always did; when it is, the same samples are
sent to the provider over HTTPS instead and no local model is needed. The arrow
leaving the box is the only path by which audio leaves the machine, and it exists
only when that component is on.

## Data Flow: Dictation Lifecycle

```
User presses Dictation key
         │
         ▼
Karabiner-Elements remaps to shell command
         │
         ▼
saxdictationctl start
         │
         ▼
Core Audio device IOProc captures microphone audio → mono PCM
         │
         ▼
User speaks
         │
         ▼
saxdictationctl stop
         │
         ▼
Audio finalized → which engine?
          │
          ├── cloud configured → CloudTranscriber uploads the WAV over HTTPS
          │                        and reads "text" from the provider's reply
          │
          └── otherwise       → WhisperEngine.transcribe() runs locally
                                   │
                                   ▼
                              Whisper.cpp produces text
          │
          ▼
TranscriptionStore saves result
         │
         ▼
Text returned via IPC
         │
         ▼
TextInjector inserts into focused app
```

## Key Design Decisions

### Why a Separate Daemon?

- **Persistence**: The daemon survives menu-bar app restarts, macOS sleep/wake, and application crashes.
- **Model Warmth**: Whisper models are large (hundreds of MB). Keeping them loaded in a daemon avoids reload on every dictation session.
- **Audio Pipeline**: FFmpeg capture benefits from a long-running process to avoid startup latency.
- **LaunchD Integration**: macOS LaunchAgents manage daemon lifecycle, including automatic restart after crashes.

> **Note on LaunchD and Audio:** LaunchAgents run as background processes and may not have GUI session access required by `avfoundation`. For background operation with audio capture, see [macOS Audio Notes](macos-audio-notes.md#for-permanent-background-operation-launchd).

### Why Unix Domain Socket?

- No network exposure.
- Filesystem permissions control access.
- Simple request/response protocol using JSON Lines.
- Low overhead compared to TCP.

### Why Not Combine Daemon and GUI?

- Separation of concerns.
- The daemon can be tested independently with `saxdictationctl`.
- The GUI is a thin client that can be replaced or run on different machines (with appropriate socket forwarding).

### Why Core Audio Directly for Audio?

- **FFmpeg's avfoundation demuxer under-delivers audio.** On current macOS it reports
  duration in real time but writes only ~83% of the samples it accounts for, so a
  recording plays back ~20% too fast with pitch shifted up and ~17% of speech
  missing, and Whisper then transcribes garbage. See
  [macOS Audio Notes](macos-audio-notes.md) for the measurements.
- Driving the device IOProc gives an exact frame count per callback (99.9-101.2% of
  wall clock measured), so a recording always lasts as long as it was spoken.
- `AudioConverter` handles format conversion (native float, any rate/channel count →
  mono 16 kHz 16-bit PCM for Whisper) at maximum quality, with no external process.
- FFmpeg is still supported as a fallback (`audio.backend: "ffmpeg"`), so a system
  where the audio unit cannot be opened still records.

> **macOS Audio Notes:** two API traps are documented in
> [macOS Audio Notes](macos-audio-notes.md) — a HAL output unit's input callback
> delivers nothing on macOS 26+, and `AudioConverterFillComplexBuffer` truncates its
> output unless end-of-input is signalled with `noErr` and a zero packet count.

### Why Is Cloud Transcription Optional?

- **The default stays local.** Dictation works, and nothing leaves the machine,
  with no key and no account.
- **One engine, two paths.** `CloudTranscriber` reuses the same `TranscriptionResult`
  as `WhisperEngine`, so capture, history, retention, and clipboard delivery are
  unchanged whichever one runs. Only the audio's last step differs.
- **The upload is the daemon's own work.** It goes over CFNetwork from C++, so there
  is no shell script, no `curl`, and nothing to install. The same keys the project
  already needs — a provider, a base URL, an API key — live in `config.json` and
  are read from and written to by the daemon.
- **Any OpenAI-compatible endpoint works.** A provider supplies a default base URL
  and nothing else, because they all speak the same multipart
  `/audio/transcriptions` route. A gateway, a proxy, or a transcription server you
  run is just a different base URL, so it needs no new code path.
- **TLS is verified.** Certificate chain validation stays on, so a recording is
  never handed to whatever answers for the provider's name.

## State Machines

### Model State

```
UNLOADED ──▶ LOADING ──▶ LOADED ──▶ INFERENCE ──▶ LOADED
                                                      │
    WARM ─────────────────────────────────────────────┘
    │
    └── IDLE ──▶ UNLOADED (if offload allowed + timeout)
```

- **UNLOADED**: No model in memory.
- **LOADING**: Model is being loaded from disk.
- **LOADED**: Model is resident and ready for inference.
- **INFERENCE**: Model is actively processing audio.
- **IDLE**: Model is loaded but not currently transcribing (only in WARM mode).
- **WARM**: Daemon intentionally keeps the model loaded even during idle periods.
- **OFFLOAD_ALLOWED**: Daemon may unload the model after an inactivity timeout.

### Daemon State

```
STOPPED ──▶ STARTING ──▶ READY ──▶ RECORDING ──▶ TRANSCRIBING ──▶ READY
     ▲                                                       │
     │                                                       │
     └─────────────────── ERROR ─────────────────────────────┘
```

## IPC Protocol

See [docs/ipc.md](ipc.md) for the full protocol specification.

## Audio Pipeline

```
macOS Core Audio HAL
  - Device selected by stable CoreAudio UID (or the system default)
  - AudioDeviceCreateIOProcID + AudioDeviceStart drive the capture
         │
         ▼
AudioConverter (Core Audio)
  - Input: device native format (typically float32, 48kHz)
  - Output: mono PCM, 16kHz, 16-bit signed
         │
         ▼
AudioCapture buffer (in memory, std::vector<int16_t>)
         │
         ├──▶ WhisperEngine::transcribe()   (local, default)
         │
         └──▶ CloudTranscriber::transcribe()
                 - wrapped as RIFF/WAVE in memory
                 - multipart/form-data POST to the provider's
                   /audio/transcriptions over HTTPS (CFNetwork)
                 - response's "text" becomes the transcription
```

There is no subprocess and no temporary file. The samples the device reports are
buffered directly in memory and handed to Whisper on stop.

**Backends.** `audio.backend` selects the capture path:

- `"coreaudio"` (default) — the HAL IOProc path above.
- `"ffmpeg"` — fallback, spawns
  `ffmpeg -f avfoundation -i ":<name>" -ar 16000 -ac 1 -f s16le -` and reads raw PCM
  from its stdout. Subject to the under-delivery defect described above.

**Rate guard.** The delivered sample count is compared against the wall clock at the
end of every recording, and the deviation is reported. With the guard enabled
(`daemon.debug`, `--debug`, or `SAXON_DEBUG=1`), a recording whose delivered rate
disagrees with the rate it was labelled with is resampled back to real-time
duration before transcription, so a misbehaving device cannot silently produce
sped-up audio. Measured effect on the FFmpeg backend: -21.3% → +1.9% drift.

`SAXON_AUDIO_DEBUG=1` additionally prints the microphone's negotiated format, which
is the quickest way to check what a device is actually delivering.

## Security

- Unix socket permissions restrict access to the local user.
- No network listeners.
- No remote procedure calls.
- No telemetry.
- No cloud dependencies unless cloud transcription is turned on, which is not the
  default.

**Cloud transcription**, when it is turned on, is the one thing that reaches a
network:

- Only the recording that is being transcribed is uploaded, and only at the
  moment it is transcribed. Nothing is sent while you are recording, and a
  recording you discard never leaves the Mac.
- The upload is HTTPS with certificate chain validation on, so a recording is not
  handed to whatever answers for the provider's name.
- The API key is stored as plain text in `config.json`, like every other setting,
  and is never sent back to a client — the settings UI is told only whether a key
  exists. Keep that file to yourself.
- Turning the feature off, or using **Remove** on the key, stops the daemon from
  holding a key at all. Removing the key also turns cloud transcription off, since
  leaving it on with no key would fail every recording.
