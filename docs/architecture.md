# Architecture

Saxon runs recognition, capture, text delivery, model lifetime and history in one
C++ daemon. The Swift app is its GUI client. Domain modules are linked into the
same daemon; moving code into a module does not create another service.

## Source domains

| Location | Responsibility |
| --- | --- |
| `daemon/src/app/` | Composition, daemon lifecycle, status and command routing |
| `daemon/src/app/commands/` | IPC adapters for recording, models, audio, output, cloud settings and history |
| `daemon/src/session/` | Dictation lifecycle, pending recording, finalization and delivery coordination |
| `daemon/src/backends/` | Common recognition contracts and append-only hypothesis reconciliation |
| `daemon/src/backends/whisper/` | whisper.cpp context and overlapping-window recognition |
| `daemon/src/backends/voz/` | Voz recognition and supervision of its Swift helper |
| `daemon/src/backends/cloud/` | Configured HTTP recognition backend |
| `daemon/src/audio/` | Capture interface, Core Audio and FFmpeg implementations, device selection, PCM conversion and WAV encoding |
| `daemon/src/output/` | Native permission checks, Unicode typing, character pacing and paste shortcut injection |
| `daemon/src/models/` | Offline model catalog, selection, loading/offloading and disk accounting |
| `daemon/src/providers/` | Provider endpoints, multipart request formatting, response parsing and HTTP transport |
| `daemon/src/storage/` | SQLite history, retained audio and retention |
| `daemon/src/config/` | Configuration loading and persistence |
| `daemon/src/ipc/` | Socket server and JSON protocol helpers |
| `macos/Saxon/Saxon/` | Swift GUI, grouped into App, IPC, MenuBar, Overlay, Settings, History and Shared |
| `scripts/setup/` | Development/install lifecycle and optional Karabiner rule asset setup |

The source include root is `daemon/src`. Includes name the domain explicitly,
for example `audio/audio_capture.h`. Backend code depends on recognition types,
audio and provider utilities; it does not depend on output or the app. Output
code does not know which recognizer produced text. Command adapters translate
between the stable IPC protocol and the domain objects.

`Daemon` is the composition root. Its command adapters remain methods on the
same owner so they share existing operation/configuration locks. They are not
independent services, and the refactor does not add interprocess IPC between
these domains.

## Recognition and delivery

`TranscriptionBackend` accepts mono PCM and `TranscriptionOptions`, returning
`TranscriptionResult`. Whisper, Voz and HTTP implement this batch contract.
`StreamingBackend` is a separate capability implemented by Whisper and Voz.
HTTP endpoints currently support whole recordings, including local servers
using the configured OpenAI-compatible endpoint.

A streaming backend publishes append-only text through a `TextSink`. It owns its
recognition worker and model-specific audio batching. It never posts keystrokes,
checks Accessibility permission, writes history, or owns a typing queue.
`recognition_delta` is shared by Whisper and Voz, so neither backend imports the
other to reconcile revised hypotheses.

`DictationSession` owns one `RecordingSession` and one `TypingQueue`. The former
keeps captured audio alive until transcription succeeds; the latter types
composed Unicode characters with the existing pacing. Accepted recognition and
successfully delivered text are distinct: history and partial-delivery errors
report the delivered prefix. A delivery failure requests recognition to stop
without waiting for a further hypothesis.

```mermaid
flowchart LR
    K[Karabiner F5] --> C[CLI]
    G[Swift GUI] --> I[Daemon IPC]
    C --> I
    I --> S[DictationSession]
    A[AudioCapture] --> S
    S --> B[Whisper / Voz / HTTP]
    B -->|Recognition updates| S
    S --> Q[TypingQueue]
    Q --> T[Native text injection]
    I --> H[History and retained audio]
```

## Shortcut lifecycle

The existing F5 path remains `scripts/dev-ctl start` on key down and `stop` on
key up. CLI and GUI use the same daemon commands.

In Type mode:

1. Check delivery permission and prepare the selected local backend.
2. Start capture and the session's delivery queue, then start recognition.
3. Recognized deltas enter the queue immediately. The queue emits characters at
   the existing pace without blocking inference or status polling.
4. On release, request the recognition worker to stop, close the microphone and
   save the complete recording, then join the worker. The decoder remains alive.
5. Decode the remaining audio/final tail using that saved recording.
6. Quiesce backend callbacks, drain queued characters, then release the session.
7. Save the delivered text in history. Success consumes pending audio; failure
   keeps it available for recovery and reports partial delivery.

Whisper retains its one-second default cadence, ten-second overlapping windows,
backlog handling and final silence padding. It still emits provisional words as
soon as available; it does not rewrite words already typed when a later window
revises them. Voz keeps its helper's live-update protocol. Type mode uses the
selected local backend even if a cloud endpoint is configured.

In clipboard mode, capture stops before batch recognition. A configured cloud
backend takes precedence; otherwise the selected local backend runs. The client
copies the returned text and asks the daemon to post the paste shortcut, as
before. Clipboard access stays with the GUI/CLI client that initiated delivery.

Lifecycle operations are serialized by the daemon. Session status locks protect
only small snapshots/pointers, not decode, thread joins or pacing waits. Session
teardown runs before backend and audio destruction. Backend cancellation must
quiesce every callback before returning, preventing old updates from reaching a
new session.

## Process and platform boundaries

- The daemon owns Core Audio capture, whisper.cpp, HTTP transport, text injection,
  model lifetime and SQLite in-process.
- The SwiftUI app owns every GUI component, including the cursor overlay, menu
  icon animation, menu content and settings/history windows. Its existing polling
  and animation behavior is preserved.
- Voz keeps the existing `vozd` Swift helper and JSON Lines pipes for its SDK/actor
  runtime. Helper retirement and restart remain backend responsibilities.
- FFmpeg remains an optional capture child process. Core Audio is the default;
  a future capture implementation belongs behind `CaptureBackend`.
- The CLI remains a short-lived socket client. Karabiner and launchd remain
  external system integrations.

## Setup and compatibility

The public commands in `Makefile`, `scripts/lifecycle.py`, `scripts/dev-ctl` and
the install/uninstall shell wrappers remain stable. `scripts/lifecycle.py`
delegates to `scripts/setup/lifecycle.py`; shared build/runtime paths remain in
`workflow_common.py`. The release profile installs per user under `~/Applications`;
the dev profile remains project-local. Bundle IDs, executable locations, config
schema, sockets and IPC fields are unchanged.

The optional shortcut tool prints a rule by default:

```sh
python3 scripts/setup/karabiner.py --profile dev
```

Adding `--install` writes only `saxon-dev.json` under Karabiner's
`assets/complex_modifications` directory. Enable that rule in Karabiner when
needed; the tool does not edit `karabiner.json` or replace an active F5 rule.
The General settings card can install the asset and enable it in the currently
selected profile. It refuses to replace another enabled F5 rule, keeps a backup
of the existing config, and checks Karabiner's live profile and the exact CLI
commands for both key-down and key-up before showing a green check. Karabiner
reloads `karabiner.json` when it changes, according to its
[file-location guide](https://karabiner-elements.pqrs.org/docs/json/location/).
The rule uses shell-quoted absolute CLI paths and a key-release action, following Karabiner's
[shell command](https://karabiner-elements.pqrs.org/docs/json/complex-modifications-manipulator-definition/to/shell-command/)
and [key-up action](https://karabiner-elements.pqrs.org/docs/json/complex-modifications-manipulator-definition/to-after-key-up/)
formats.

The nested `Saxon Engine.app` still owns capture/injection identity and packaged
helper dependencies. This source refactor does not reset macOS permissions.
Development engine rebuilds still have the existing ad-hoc signing limitations.
See [installation](installation.md) for paths, packaging and lifecycle behavior,
[IPC](ipc.md) for the client contract, and [audio notes](macos-audio-notes.md) for
capture implementation details.

## Validation

The daemon suite covers capture, pending-audio recovery, shortcut streaming and
finalization, status responsiveness during slow inference, model lifetime,
provider request formatting, history, permission verdicts and character pacing.
`test_dictation_session` adds coverage for partial startup, switching backends,
callback cancellation, delivery failure and final decoder exceptions.

`scripts/test-app.sh` compiles the moved Swift state/client files and tests them
against daemon-generated IPC fixtures. Setup tests use temporary homes and never
change the active Karabiner profile. The optional real-Whisper speech test uses
mock text injection, so fixture transcripts cannot type into a user's document.
