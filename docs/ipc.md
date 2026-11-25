# IPC Protocol

Protocol version: `1`

All messages are JSON Lines (one JSON object per line) over a Unix domain socket.

## Socket Location

Default: `/tmp/saxon-UID-release/daemon.sock`; development uses `/tmp/saxon-UID-dev/daemon.sock` (`UID` is the numeric user ID). The parent directory is private (0700), and the daemon owns a lock that prevents another instance from stealing its socket.

Configurable via `daemon.socket_path` in the config file. Clients accept `SAXDICTATIOND_SOCKET` for isolated testing. The installer writes the selected profile’s endpoint.

## Request Format

```json
{
  "command": "status",
  "id": "optional-request-id",
  "params": {}
}
```

## Response Format

Success:
```json
{
  "ok": true,
  "command": "status",
  "id": "optional-request-id",
  "data": {}
}
```

Error:
```json
{
  "ok": false,
  "command": "status",
  "id": "optional-request-id",
  "error": "error code",
  "message": "human-readable description"
}
```

## Commands

### status
Get current daemon status. `protocol_version` is `1`, `pid` identifies the responding process, `microphone_authorization` is `authorized`, `denied`, `restricted` or `not_determined` (queried silently through AVFoundation), `keep_mic_warm` is the saved idle-capture preference, `mic_warm_active` reports whether the native input stream is open, and `downloading_voz` reports an active helper download. Lifecycle scripts refuse replacement while recording, pending audio, loading, transcription or a Voz download is active.

**Request:**
```json
{"command": "status"}
```

**Response:**
```json
{
  "ok": true,
  "state": "ready",
  "model_state": "idle",
  "model": "whisper-large-v3",
  "selected_model": "whisper-large-v3",
  "model_path": "/path/to/model.bin",
  "warm": true,
  "keep_mic_warm": false,
  "mic_warm_active": false,
  "recording": false,
  "cloud_configured": false
}
```

`model` is the Whisper model currently loaded by Saxon and is empty when none is
loaded. `selected_model` is the saved preference, which is reported whether or
not that model is loaded. The two are separate on purpose: `selected_model`
survives a restart and an unload, while `model` changes as models come and go.

`model_state` is `unloaded`, `loading`, `loaded`, `idle`, `inference`, or
`unloading`. `idle` means loaded and held warm by Saxon, not guaranteed physical
RAM residency. These model identity/state fields describe Whisper; Voz reports
its own `loaded` and `loading` booleans in `voz`. `warm` is the saved policy for
the selected local backend. `inactivity_timeout_seconds` reports the saved idle
timeout, and `memory_pressure` reports elevated macOS memory pressure.
`state` is the coarse activity
shown in the menu bar.

`cloud_configured` is `true` when cloud transcription is on, a key is saved, and
the endpoint resolves. It is `true` even with no model selected or loaded, since
a ready provider replaces the local engine for the next recording. See
[get_cloud](#get_cloud).

`output_mode` and `injection` use the same objects as `get_output_mode`, including
the current permission verdict on every poll. Older builds emitted a string for
`output_mode` and a boolean `injection_available`; the app accepts that format
as well. `local_engine` reports the saved `whisper` or `voz` choice, independently
of whether cloud transcription is currently active. `voz` reports helper and
cached-model availability.

`status` also returns a `capture_diagnostics` object for the current or most
recent capture. Successful recording-control responses include the same object.
Its values survive stop, transcription, and discard until the next capture
attempt; `session_id` starts at zero and increments per attempt within a daemon
process. This is independent of the top-level `recording` flag.

| Field | Meaning |
| --- | --- |
| `session_id` | Capture attempt number; zero means no attempt yet. |
| `backend` | Capture backend in use, such as `coreaudio` or `ffmpeg`. |
| `input_device_uid` | Selected device UID at capture start; empty means system default. |
| `health` | `idle`, `starting`, `waiting_for_audio`, `streaming`, `stalled`, `stopping`, `stopped`, or `failed`. |
| `backend_running` | Whether the backend reports active I/O; this alone does not establish that audio is arriving. |
| `finished` | Whether this attempt has ended and its timings are frozen, including failed attempts. |
| `elapsed_ms` | Time since capture was requested inside the daemon; frozen when capture ends. |
| `idle_before_start_ms` | Time since Saxon's previous capture ended; `null` when unknown, including the first attempt. Other apps may still have been using the mic. |
| `backend_start_ms` | Time from that request until the backend's start method successfully returned. |
| `first_audio_ms` | Time from that request until the first nonempty buffer of converted PCM reached the collector. |
| `last_audio_age_ms` | Time since the last nonempty buffer, measured at query time or capture end. |
| `max_audio_gap_ms` | Longest gap after audio first arrived, including the current or final gap. |
| `received_samples` | Total input samples delivered to the collector, before optional rate correction; independent of the pending recording's sample count. |

Missing milestones are JSON `null`, not zero. All durations use a monotonic
clock and milliseconds. They exclude hotkey/IPC delivery before the daemon's
capture request and menu-bar polling afterward. `backend_start_ms` includes
backend setup; it is not a hardware-only wake measurement. Audio may arrive
before the start method returns, so `first_audio_ms` can be smaller than
`backend_start_ms`.

`waiting_for_audio` means no audio has arrived yet, including while a microphone
permission prompt is pending. `stalled` means a previously flowing stream has
delivered no nonempty buffers for at least two seconds. Silent PCM still counts
as flowing audio. New buffers restore `streaming`; a backend that unexpectedly
stops reports `failed`. These diagnostics do not restart the microphone, change
the recording state, or discard captured audio.

### start_recording

Begin microphone capture.

**Request:**
```json
{"command": "start_recording"}
```

**Response:**
```json
{"ok": true}
```

### stop_recording

Stop capture and transcribe.

If the selected model is not currently resident, it is loaded as part of this
call, so the first dictation after a cold start works without a separate load.
The answer comes only once the whole thing is done, which for a large model can
take a while. When nothing is selected at all there is nothing to load, and the
call returns `model_not_loaded` with the recording kept in memory.

When [cloud transcription](#get_cloud) is ready — on, with a key and an endpoint
— the recording is sent to the provider instead, and no local model is selected
or loaded. The response is the same shape either way.

**Request:**
```json
{"command": "stop_recording"}
```

**Response:**
```json
{
  "ok": true,
  "transcription": "transcribed text here",
  "duration_ms": 1500
}
```

### load_model

Load a Whisper model by name. The catalog entry and the file behind it are checked
before the engine runs, so a missing path is reported immediately rather than as an
engine failure. The daemon answers only once the model is fully resident, which for a
large model can take a while.

**Request:**
```json
{
  "command": "load_model",
  "params": {
    "name": "Whisper Large"
  }
}
```

**Response:**
```json
{"ok": true}
```

Failures return `model_not_found` for an unknown name, `model_file_missing` with the
path it looked for, `model_busy` while another model operation or transcription runs,
or `model_load_failed` with the engine's own reason.

Loading also selects, so the name is written to `model_management.selected_model`
in the config file. A config that cannot be written returns `config_write_failed`
and the model is unloaded again, so the daemon never holds a model the daemon
would not restore on the next start.

### select_model

Choose which model to use without loading it. This is the persistent setting;
whether the model ends up in memory is a separate question answered by warm mode
and by load-on-demand during transcription.

An empty name clears the selection. Any other name must be in the catalog, and is
written to `model_management.selected_model`.

If a different model is currently loaded it is unloaded first, so the reported
load state never describes a model the user has moved on from. When warm mode is
on, the newly selected model is loaded instead, because warm mode means holding a
model at all times.

**Request:**
```json
{"command": "select_model", "params": {"name": "Whisper Large"}}
```

**Response:**
```json
{"ok": true}
```

A name outside the catalog returns `model_not_found`, and a config that cannot
be written returns `config_write_failed`. In both cases the previous selection
stays in force.

### unload_model

Unload the current model to free memory. The selected model is left alone, so
the choice survives and the next transcription simply loads it again.

**Request:**
```json
{"command": "unload_model"}
```

**Response:**
```json
{"ok": true}
```

### set_warm_mode

Enable or disable warm mode for the selected local engine, and persist the
preference. Enabling loads the model without synthetic inference. A failed or
busy load returns an error instead of enabling warmth. Disabling starts a fresh
inactivity countdown. The reply contains the updated status fields.

**Request:**
```json
{
  "command": "set_warm_mode",
  "params": {
    "enabled": true
  }
}
```

**Response:**
```json
{"ok": true, "warm": true, "inactivity_timeout_seconds": 300}
```

### eject_model

Persist warmth off and immediately release both local models/helpers. The model
selection and files are retained. Refused while recording, transcribing, or
another model operation is in progress. A config-write failure leaves both the
preference and loaded model unchanged. Returns updated status.

```json
{"command": "eject_model"}
```

### set_automatic_memory_management

Enable or disable automatic model memory management for both Whisper and Voz.
The saved `model_management.automatic_memory_management` setting defaults to
`true` when absent and is reported as `automatic_memory_management` in status.
Returns updated status; a failed config write leaves the previous value active.

```json
{"command": "set_automatic_memory_management", "params": {"enabled": false}}
```

When disabled, Saxon skips inactivity and memory-pressure unloading and does not
block warm-model loading under memory pressure. Loaded models remain available
across transcriptions. This setting does not load a model or change the selected
model or Keep Model Warm preference. Explicit unloading, Eject, model/engine
switching, and shutdown still release models. Enabling it again starts a fresh
idle countdown and resumes memory-pressure handling.

### set_inactivity_timeout

Set the saved idle timeout for both local engines, in whole seconds from 60 to
3600. Changing it restarts the countdown. Keep Model Warm suppresses idle
unloading of the selected local engine. The timeout has no effect while automatic
model memory management is disabled. Returns updated status.

```json
{"command": "set_inactivity_timeout", "params": {"seconds": 300}}
```

With automatic model memory management enabled, macOS memory pressure can release
an idle model even with warmth enabled. This
does not turn off the saved preference or automatically reload the model when
pressure clears; real dictation or an explicit load is needed. Inference,
recording, and model operations are never interrupted by the maintenance pass.

### list_models

List the model catalog, each model's size on disk, and the storage summary that
backs the app's model management screen.

**Request:**
```json
{"command": "list_models"}
```

**Response:**
```json
{
  "ok": true,
  "models": [
    {
      "name": "Whisper Small",
      "path": "ggml-small.bin",
      "description": "Fast, lower accuracy",
      "size_bytes": 162531944,
      "available": true,
      "loaded": false
    }
  ],
  "current": "Whisper Large",
  "storage": {
    "model_dir": "/Users/me/Library/Application Support/Saxon/models",
    "models_installed": 2,
    "models_total": 4,
    "max_models_on_disk": 2,
    "over_limit": false,
    "size_bytes": 1673524224,
    "free_bytes": 51239401472
  }
}
```

`size_bytes` for a model is zero when it has not been downloaded. `storage.size_bytes`
is the whole model directory, and `storage.free_bytes` is the free space left on the
volume holding it. Both follow symlinks, so a model linked from another directory
reports the size of the file it points at.

### set_max_models

Set how many models may stay on disk. The new value is written back to
`model_management.max_models_on_disk` in the config file, so it survives a restart.

**Request:**
```json
{
  "command": "set_max_models",
  "params": {
    "max": 2
  }
}
```

**Response:**
```json
{"ok": true, "max_models_on_disk": 2}
```

A value outside 1–16 returns `invalid_params`. Lowering the limit below the number
of models already installed returns `max_models_below_installed`; delete models first.

### delete_model

Delete a model file from the model directory. A model linked from another directory
loses only the link, and the model must not be the one currently loaded.

**Request:**
```json
{
  "command": "delete_model",
  "params": {
    "name": "Whisper Medium"
  }
}
```

**Response:**
```json
{"ok": true, "models": [], "storage": {}}
```

The response is a full `list_models` response, so a client can refresh from it.
Refusals return `model_not_found`, `model_in_use`, or `model_outside_storage`.

### list_history

List stored transcriptions, newest first, along with the total number of entries
and the retention policy currently in force.

**Request:**
```json
{
  "command": "list_history",
  "params": {
    "limit": 50,
    "offset": 0
  }
}
```

**Response:**
```json
{
  "ok": true,
  "entries": [
    {
      "id": 42,
      "timestamp": "2026-01-15T10:30:00Z",
      "duration_ms": 1500,
      "model": "Whisper Large",
      "language": "en",
      "text": "Hello world",
      "has_audio": true
    }
  ],
  "total": 128,
  "retention": {
    "mode": "days",
    "days": 30,
    "count": 100,
    "retain_audio": true,
    "stored": 128,
    "with_audio": 96
  }
}
```

`total` and `retention.stored` describe the whole history regardless of `limit`.
`has_audio` is false when the entry has no recording to play back, either because
audio retention was off at the time or because the file has since been removed.

### get_retention

Read the retention policy without listing entries.

**Request:**
```json
{"command": "get_retention"}
```

**Response:**
```json
{"ok": true, "retention": {"mode": "count", "days": 30, "count": 100, "retain_audio": false, "stored": 42, "with_audio": 0}}
```

### set_retention

Change the retention policy. Only the fields present in `params` are changed, so
the policy and the audio flag can be set independently. Values are written back to
`config.json`, and the new policy is applied immediately — lowering the limit
deletes the entries that fall outside it along with their audio files.

**Request:**
```json
{
  "command": "set_retention",
  "params": {
    "mode": "count",
    "count": 100,
    "retain_audio": true
  }
}
```

**Response:**
```json
{"ok": true, "retention": {"mode": "count", "days": 30, "count": 100, "retain_audio": true, "stored": 100, "with_audio": 100}}
```

`mode` is `days` or `count`; `days` is 0–3650 and `count` is 0–100000. Both must be
whole numbers. Anything else returns `invalid_params` and leaves the policy alone.
A `config.json` that cannot be written returns `config_write_failed` and likewise
changes nothing.

### list_audio_devices

List the microphones currently attached, along with the one the daemon is
recording from.

**Request:**
```json
{"command": "list_audio_devices"}
```

**Response:**
```json
{
  "ok": true,
  "audio_devices": [
    {"id": "BuiltInMicrophoneDevice", "name": "MacBook Pro Microphone", "is_default": false},
    {"id": "58-18-62-12-CB-DD:input", "name": "Studio Headset", "is_default": true}
  ],
  "input_device": "BuiltInMicrophoneDevice"
}
```

`id` is the CoreAudio device identifier. It is what gets saved, so a preference
keeps pointing at the same physical microphone even when macOS renames it or
enumerates the devices in a different order. `is_default` marks the microphone
macOS is routing to, which is the one used when `input_device` is empty.

Devices that cannot record are omitted, so every listed entry is usable.

### request_microphone_access

Request the macOS microphone prompt when authorization is `not_determined`.
This does not begin recording. If access was denied previously, the user must
change it in System Settings.

**Request:**
```json
{"command": "request_microphone_access"}
```

**Response:**
```json
{"ok": true, "microphone_authorization": "not_determined"}
```

### set_input_device

Choose the microphone to record from. An empty `id` follows the system default,
so the daemon keeps working when headphones appear or disappear. Any other value
pins one microphone, which is written back to `config.json` as
`audio.input_device` and takes effect on the next recording.

**Request:**
```json
{"command": "set_input_device", "params": {"id": "BuiltInMicrophoneDevice"}}
```

**Response:**
```json
{"ok": true, "audio_devices": [], "input_device": "BuiltInMicrophoneDevice"}
```

`id` is required. An id that no attached device answers to returns
`unknown_input_device` and changes nothing, so a stale preference fails loudly
instead of silently recording from a different microphone. A change during an
active recording returns `recording_in_progress`, and a `config.json` that
cannot be written returns `config_write_failed`. In every one of those cases the
saved choice is left as it was.

To see the ids, run `saxdictationctl list-audio-devices` or call
`list_audio_devices` first.

### set_keep_mic_warm

Keep the native CoreAudio input stream open between recordings. Audio received
while idle is discarded. This requires existing microphone authorization and
is saved as `audio.keep_mic_warm`; the daemon restores it at launch without
showing a permission prompt. `mic_warm_active` reports whether the stream is
currently open. The setting is off by default.

**Request:**
```json
{"command": "set_keep_mic_warm", "params": {"enabled": true}}
```

**Response:** the updated `status` object, including `keep_mic_warm` and
`mic_warm_active`.

### get_recording

Fetch the audio kept for one entry, as base64-encoded RIFF/WAVE. Clients decode
the bytes and play them directly.

**Request:**
```json
{
  "command": "get_recording",
  "params": {
    "id": 42
  }
}
```

**Response:**
```json
{"ok": true, "audio_base64": "UklGRi...", "sample_rate": 16000}
```

An entry with no retained audio returns `recording_not_found` with a message saying
to enable `retain_audio` for future recordings.

### search_history

Search transcription text.

**Request:**
```json
{
  "command": "search_history",
  "params": {
    "query": "meeting notes"
  }
}
```

### get_cloud

Read the saved cloud transcription settings. The API key is never returned; only
`has_api_key` says whether one is present.

**Request:**
```json
{"command": "get_cloud"}
```

**Response:**
```json
{
  "ok": true,
  "cloud": {
    "enabled": true,
    "provider": "groq",
    "base_url": "",
    "endpoint": "https://api.groq.com/openai/v1/audio/transcriptions",
    "model": "whisper-large-v3-turbo",
    "long_model": "whisper-large-v3",
    "long_recording_seconds": 1000,
    "prompt": "",
    "timeout_seconds": 120,
    "has_api_key": true
  },
  "cloud_configured": true
}
```

`cloud_configured` is `true` only when cloud transcription is on, a key is saved,
and the endpoint resolves — in other words, when the next recording will actually
be sent to the provider. `status` reports the same flag, so a client can explain
why dictation works with no local model loaded.

### set_cloud

Change any subset of the cloud settings. Only the fields present in the request
move, so one control cannot reset another back to its default. Everything that
changes is written to `config.json` under the `cloud` section, which is created
if it is not already there.

**Request:**
```json
{
  "command": "set_cloud",
  "params": {
    "provider": "groq",
    "api_key": "gsk-...",
    "enabled": true
  }
}
```

**Response:**
```json
{"ok": true, "cloud": { }, "cloud_configured": true}
```

| Parameter | Type | Meaning |
| --- | --- | --- |
| `enabled` | bool | Use the provider instead of a local model for dictation |
| `provider` | string | `groq`, `openai`, or `custom` |
| `base_url` | string | Replaces the provider's default endpoint; empty restores it |
| `api_key` | string | Replaces the saved key |
| `model` | string | Model asked for on every request; cannot be empty |
| `long_model` | string | Model used past `long_recording_seconds`; cannot be empty |
| `long_recording_seconds` | int | Length at which `long_model` takes over, 0 to 86400 |
| `prompt` | string | Words sent as context; empty omits the field from the request |

An unknown `provider` returns `invalid_params` listing the ones that exist.
Enabling cloud transcription without a key, or without an endpoint a custom
provider can resolve, returns `cloud_not_configured` rather than leaving a
setting that fails on the next recording. A `config.json` that cannot be written
returns `config_write_failed`, and in every failure case the saved settings are
left exactly as they were.

### clear_cloud_api_key

Forget the saved API key. Cloud transcription is turned off in the same step,
because leaving it on with no key would fail every recording.

**Request:**
```json
{"command": "clear_cloud_api_key"}
```

**Response:**
```json
{"ok": true, "cloud": { }, "cloud_configured": false}
```

### test_cloud

Check the endpoint, the key, and the model name against the real provider by
uploading a tenth of a second of silence. No transcription comes back, and nothing
is stored in history.

**Request:**
```json
{"command": "test_cloud"}
```

**Response:**
```json
{"ok": true, "cloud": { }, "cloud_configured": true, "message": "The provider accepted the request"}
```

A missing key or endpoint returns `cloud_not_configured` before anything is sent.
A request that is refused or that never reaches the provider returns
`cloud_test_failed`, with the provider's own explanation as the message where
there is one — a bad key reads as `Invalid API Key`, not as a generic failure.

### get_output_mode

Read where finished text goes, and whether the daemon is allowed to type it.

**Request:**
```json
{"command": "get_output_mode"}
```

**Response:**
```json
{"ok": true,
 "output_mode": {"mode": "clipboard", "streaming": false,
                 "stream_chunk_ms": 1000, "stream_commit_ms": 0},
 "injection": {"available": false, "reason": "..."}}
```

`mode` is `clipboard` or `stream`. `streaming` is true only while a stream is
actually running, so a client can tell "set to stream" from "streaming right now".
`injection` reports Accessibility access for streaming text or automatic paste;
`reason` is present only when `available` is false.

Whisper typing decodes overlapping ten-second audio windows, normally after each
second of new audio. The first returned hypothesis is delivered immediately;
`stream_commit_ms` is a legacy field and now reports zero. Revisions are aligned
against the preceding hypothesis so only new text is appended. Already typed
words are not rewritten, so eager output may retain provisional recognition errors.

Whisper and Voz send recognized text through a separate typing queue. It posts
one composed character at a time, normally 25 ms apart, with 35 ms after spaces,
45 ms after commas/colons/semicolons and 70 ms after sentence punctuation/newlines.
Recognition continues while letters are delivered. F5 release stops capture
immediately, then drains the final text at the same pace before reporting
`delivery: "typed"`. Shutdown cancels pending letters. Copy/paste delivery is
unchanged.

The F5 shortcut uses `start_recording` on press and `stop_recording` on release.
Release closes capture, joins the streaming worker, decodes the remaining audio,
and only then frees the decoder. Successful stop replies have `delivery: "typed"`;
clients must not paste them again. A decode or injection failure returns
`ok: false`, `error: "streaming_failed"`, `delivery: "partial"`, and preserves the
recording for recovery. Status exposes `stream_error` and `stream_passes` without
including transcript text. Streaming always uses the selected local engine,
even when a cloud provider is configured.

### set_output_mode

Switch between leaving the finished text on the clipboard and typing it as it is
recognised. Persisted to the `transcription` section of the config file.

**Request:**
```json
{"command": "set_output_mode", "params": {"mode": "stream"}}
```

**Response:**
```json
{"ok": true, "output_mode": { }, "injection": { }}
```

The response carries the mode the daemon actually stored, so a client can put the
control back where it belongs after a refusal. Three refusals are possible:

- `streaming_in_progress` — the mode cannot change mid-stream.
- `input_injection_unavailable` — `stream` needs Accessibility, which is not
  granted. `clipboard` is always allowed.
- `invalid_params` — `mode` is neither `clipboard` nor `stream`.

### get_input_injection

Read the Accessibility verdict on its own, without asking about the mode.

**Request:**
```json
{"command": "get_input_injection"}
```

**Response:**
```json
{"ok": true, "injection": {"available": true}}
```

The injection object also includes optional diagnostic fields: `authorization`
(`granted`, `denied`, `unknown`, or `unsupported`), `executable_path`,
`accessibility_trusted`, and `event_posting_preflight`. `available` follows the
live `IOHIDCheckAccess` event-posting verdict. The other two permission checks are
diagnostic only because their results can remain cached in a running process.

### paste_clipboard

Send ⌘V to the currently focused application. The client must first put the
text on the general pasteboard. This sends the shortcut even if no text field is
focused; the receiving app decides whether it has a paste target. The command
requires Accessibility permission and returns `input_injection_unavailable` if
the daemon has not been authorized.

**Request:**
```json
{"command": "paste_clipboard"}
```

**Response:**
```json
{"ok": true}
```

### request_input_injection

Raise the macOS Accessibility prompt. Modal, so it is only ever sent from an
explicit user action — never on connect or on a poll.

**Request:**
```json
{"command": "request_input_injection"}
```

**Response:**
```json
{"ok": true, "injection": {"available": false, "reason": "..."}}
```

The answer reflects the state at the moment the command returns; the prompt does
not wait for a decision in System Settings. The app silently refreshes permission
through status polling and on return to Settings. Already-granted access does not
raise another prompt. The permission belongs to `saxdictationd`, which posts the
keyboard events; the menu-bar app's optional cursor overlay has a separate grant.

### shutdown

Gracefully shut down the daemon.

**Request:**
```json
{"command": "shutdown"}
```

**Response:**
```json
{"ok": true}
```

## Error Codes

| Code | Description |
|------|-------------|
| `invalid_command` | Unknown command |
| `invalid_params` | Missing or invalid parameters |
| `not_recording` | No recording in progress |
| `recording_in_progress` | Already recording |
| `unknown_input_device` | The requested microphone is not attached |
| `model_not_loaded` | No model is selected, so there was none to load |
| `model_load_failed` | Failed to load model |
| `model_unload_failed` | Failed to unload model |
| `model_inference_in_progress` | Cannot change model during inference |
| `model_file_missing` | The catalog entry has no file at the configured model path |
| `model_not_found` | Model is not in the catalog, or its file is absent |
| `model_in_use` | Cannot delete the model that is currently loaded |
| `model_outside_storage` | Model path resolves outside the model directory |
| `model_delete_failed` | Failed to delete the model file |
| `max_models_below_installed` | Limit is lower than the models already on disk |
| `cloud_not_configured` | Cloud transcription needs a key or a resolvable endpoint |
| `cloud_test_failed` | The provider refused, or could not be reached |
| `config_write_failed` | A setting could not be written to the config file, so it was not changed |
| `input_injection_unavailable` | Typing as you go needs Accessibility access, which is not granted |
| `streaming_in_progress` | The output mode cannot change while a stream is running |
| `microphone_denied` | Microphone permission not granted |
| `audio_capture_failed` | Failed to capture audio |
| `transcription_failed` | Failed to transcribe audio |
| `history_not_found` | History entry not found |
| `recording_not_found` | No audio was retained for this entry |
| `internal_error` | Unexpected internal error |
| `not_implemented` | Feature not yet implemented |
