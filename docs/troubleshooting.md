# Troubleshooting

## Daemon Won't Start

### Check LaunchAgent Status

```bash
launchctl list | grep saxdictationd
```

If not listed, load it:

```bash
launchctl load ~/Library/LaunchAgents/com.saxon.dictation.plist
```

### Check Logs

```bash
tail -f ~/Library/Logs/saxdictationd.log
```

### Common Issues

**Socket already in use:**
```bash
rm /tmp/saxdictationd.sock
```

**Permission denied on socket:**
```bash
ls -la /tmp/saxdictationd.sock
chmod 600 /tmp/saxdictationd.sock
```

**Model not found:**
Ensure model files exist at `~/Library/Application Support/Saxon/models/`. If missing, symlink from whisper.cpp:
```bash
ln -sf ~/whisper.cpp/models/ggml-medium.bin ~/Library/Application\ Support/Saxon/models/ggml-medium.bin
```

## Microphone Permission Denied

Microphone capture does not require a transcription model. Use `saxdictationctl start-recording` to start capture and `saxdictationctl stop-capture` to stop it without inference. Load a model and use `saxdictationctl transcribe-recording` afterward, or `saxdictationctl discard-recording` to release the audio. The app exposes the same pending-recording controls. Pending audio is held in memory and is lost when the daemon restarts.

FFmpeg startup and device errors are reported by the capture component. Recording/transcription errors in the app remain visible across successful connection polls.

1. Open **System Settings** → **Privacy & Security** → **Microphone**
2. Enable access for Terminal (CLI usage) or the menu-bar app

## Daemon Crashes Repeatedly

Check the log for the crash reason. Common causes:
- Missing model files
- Corrupted Whisper model
- FFmpeg not installed or not in PATH

## Transcription is Slow

- Ensure the model is loaded and warm mode is enabled.
- Use a smaller model (Small instead of Large).
- Check CPU usage: `ps aux | grep saxdictationd`
- Consider enabling Core ML acceleration in whisper.cpp build.

## Menu-Bar App Shows "Disconnected"

The menu-bar app connects to the daemon via a Unix socket. If it shows disconnected:
1. Verify the daemon is running: `saxdictationctl status`
2. Check the socket path matches between daemon config and app settings
3. Restart the daemon: `launchctl kickstart -k gui/$(id -u)/com.saxon.dictation`

## Recording Captures No Audio or Very Little Audio

This is the most common issue on macOS and has a specific cause.

### Root Cause: avfoundation Requires GUI Session

macOS's `avfoundation` audio device (used by FFmpeg for microphone capture) requires the process to be in the user's GUI session. When the daemon is started with `nohup` or runs as a detached background process, it loses this connection.

**Symptom:** FFmpeg captures only 0.5-0.8 seconds of audio regardless of recording duration, or captures silence (`[BLANK_AUDIO]`).

**Fix:** Start the daemon in the foreground session (not detached):
```bash
# Don't do this (detaches from GUI session):
nohup ./build/daemon/saxdictationd &

# Do this (keeps GUI session connection):
./build/daemon/saxdictationd &
```

### No nohup Needed in Interactive Use

Starting with `&` (without nohup) keeps the process in your terminal's process group and GUI session. The daemon will continue running after you close the terminal window (it ignores SIGHUP by default in modern shells), or you can use `disown`:
```bash
./build/daemon/saxdictationd & disown
```

### For Permanent Background Service (launchd)

The LaunchAgent at `~/Library/LaunchAgents/com.saxon.dictation.plist` runs as a background service. If it loses GUI session access:
1. Check that the LaunchAgent is loaded: `launchctl list | grep saxdictationd`
2. Verify TCC microphone permission: System Settings → Privacy & Security → Microphone
3. If the daemon needs to run detached with full audio access, consider using a helper tool or ensuring the launchd session inherits GUI access.

### Testing Without a Microphone

If you don't have a working microphone or want to test the full pipeline without one, use the verification script:
```bash
python3 build/verify-local.py
```
This feeds the JFK sample WAV file through the daemon's audio pipeline and verifies transcription output.

## Shutdown Shows FFmpeg "Broken Pipe" Errors

When the daemon shuts down, it kills the FFmpeg subprocess. FFmpeg prints stderr errors about broken pipes and muxing failures. These are expected and harmless but noisy.

**Status:** Fixed in `daemon/src/audio_capture.cpp` — FFmpeg stderr is redirected to `/dev/null`.

If you still see these errors after updating, they indicate FFmpeg crashed unexpectedly (not normal shutdown).

## Transcription Returns `[BLANK_AUDIO]`

Whisper returns `[BLANK_AUDIO]` when it detects silence in the captured audio. Causes:
1. **No speech during recording** — Speak louder or longer.
2. **Mic not connected** — Check `system_profiler SPAudioDataType`.
3. **Wrong input device** — Verify with: `ffmpeg -f avfoundation -list_devices true -i "" 2>&1 | grep microphone`
4. **Mic permission revoked** — Re-enable in System Settings → Privacy & Security → Microphone.

## `[INVELDemon]` or Garbled Text in Transcription

This is not a bug in the daemon — it's Whisper misinterpreting hardware sounds. Common misrecognitions:
- Fan noise → `[whirring]`, `[humming]`
- Keyboard clicks → `[clacking]`, `[typing]`
- Door sounds → `[door slamming]`, `[door squeaking]`
- Ambient static → `[static]`, `[crackling]`

To reduce this: use a closer mic, speak clearly, or increase the recording threshold.

## Model Loading Fails After Update

If you updated whisper.cpp models, the symlinks in `~/Library/Application Support/Saxon/models/` still point to old filenames. Remove and recreate:
```bash
rm ~/Library/Application\ Support/Saxon/models/ggml-*.bin
ln -sf ~/whisper.cpp/models/ggml-medium.bin ~/Library/Application\ Support/Saxon/models/ggml-medium.bin
# Repeat for other models
```

The app now names the path it tried, so a broken symlink shows up directly in the
Models tab as `No model file at .../ggml-medium.bin` instead of a silent spinner.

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
