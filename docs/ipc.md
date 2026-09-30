# IPC Protocol

Protocol version: `1`

All messages are JSON Lines (one JSON object per line) over a Unix domain socket.

## Socket Location

Default: `/tmp/saxdictationd.sock`

Configurable via `daemon.socket_path` in the config file.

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
Get current daemon status.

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
  "recording": false
}
```

`model` is the model currently resident in memory and is empty when none is
loaded. `selected_model` is the saved preference, which is reported whether or
not that model is loaded. The two are separate on purpose: `selected_model`
survives a restart and an unload, while `model` changes as models come and go.

`model_state` is `unloaded`, `loading`, `loaded`, `idle`, `inference`, or
`unloading`. `idle` means loaded and held warm. `state` is the coarse activity
shown in the menu bar.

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

Enable or disable warm mode.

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
{"ok": true}
```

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
| `config_write_failed` | A setting could not be written to the config file, so it was not changed |
| `microphone_denied` | Microphone permission not granted |
| `audio_capture_failed` | Failed to capture audio |
| `transcription_failed` | Failed to transcribe audio |
| `history_not_found` | History entry not found |
| `recording_not_found` | No audio was retained for this entry |
| `internal_error` | Unexpected internal error |
| `not_implemented` | Feature not yet implemented |
