# Architecture

## Overview

Saxon is a local-first macOS dictation system consisting of three main components:

1. **saxdictationd** - A C++ daemon that manages Whisper inference, audio capture, and transcription history.
2. **Saxon (SwiftUI menu-bar app)** - A lightweight macOS menu-bar application that communicates with the daemon.
3. **launchd** - A macOS launch agent that manages the daemon lifecycle.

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
│  │  ┌──────────┐  ┌────────────────┐   ││  ┌───────────────────┐  │  │
│  │  │   IPC    │  │ ModelManager   │   ││  │   HistoryView     │  │  │
│  │  │ Server   │  │ (warm/offload) │   ││  │  (history UI)     │  │  │
│  │  └──────────┘  └────────────────┘   ││  └───────────────────┘  │  │
│  │                                      ││                         │  │
│  │  ┌────────────────────────────────┐  ││  ┌───────────────────┐  │  │
│  │  │ TranscriptionStore (SQLite)    │  ││  │   SettingsView    │  │  │
│  │  │  - history                     │  ││  │  (configuration)  │  │  │
│  │  │  - search                      │  ││  └───────────────────┘  │  │
│  │  └────────────────────────────────┘  ││                         │  │
│  └──────────────────────────────────────┘│  └───────────────────┘  │  │
│                                          │                         │  │
│  ┌──────────────────────────────────────┐│                         │  │
│  │        launchd (LaunchAgent)         ││                         │  │
│  │  ~/Library/LaunchAgents/             ││                         │  │
│  │  com.saxon.dictation.plist           ││                         │  │
│  └──────────────────────────────────────┘│                         │  │
└─────────────────────────────────────────────────────────────────────┘
```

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
FFmpeg captures microphone audio → mono PCM
         │
         ▼
User speaks
         │
         ▼
saxdictationctl stop
         │
         ▼
Audio finalized → WhisperEngine.transcribe()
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

### Why FFmpeg for Audio?

- Consistent audio pipeline across different macOS versions and hardware.
- Handles format conversion (any input → mono 16kHz PCM for Whisper).
- Well-tested and widely available.

> **macOS Audio Note:** FFmpeg uses `avfoundation` for microphone input. Avfoundation requires the process to be in the user's GUI session. Do not start the daemon with `nohup`. See [macOS Audio Notes](macos-audio-notes.md) for details.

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
macOS Core Audio / AVAudioEngine
         │
         ▼
FFmpeg subprocess
  - Input: default audio device or specified input
  - Output: mono PCM, 16kHz, 16-bit signed
         │
         ▼
Named pipe or temporary file
         │
         ▼
WhisperEngine::transcribe()
```

FFmpeg command example:
```bash
ffmpeg -f avfoundation -i ":0" -ar 16000 -ac 1 -f s16le -
```

## Security

- Unix socket permissions restrict access to the local user.
- No network listeners.
- No remote procedure calls.
- No telemetry.
- No cloud dependencies after initial setup.
