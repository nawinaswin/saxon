# macOS Audio Notes

> Historical investigation notes: paths and direct/nohup launch recipes below
> describe earlier builds and are not the current workflow. Use `make run` or
> `make PROFILE=release install`, which launch the bundled engine in the user's
> GUI launchd domain. `nohup` alone is not a general explanation for TCC/audio
> failures. See [the current workflow](installation.md) and diagnose the running
> process, permission verdict and capture diagnostics before changing anything.


> These notes document macOS-specific audio behavior encountered during development of saxon's microphone capture pipeline. They serve as a reference for future developers working on audio features on macOS.

---

## 0. FFmpeg avfoundation Under-Delivers Audio (and Why It Was Replaced)

FFmpeg's `avfoundation` demuxer reports audio duration in real time but writes
substantially fewer samples than that duration implies. Measured on macOS 27:

| microphone | audio delivered vs. wall clock |
| --- | --- |
| `MacBook Pro Microphone` | 83.6% |
| `locked inbuilt microphone` | 82.7% |
| `DeepBlueBass` (system default, `:0`) | 92.7%, and unstable: sometimes pure silence, sometimes +80% |

FFmpeg's own statistics make the gap visible. Requesting 8 seconds:

```
time=00:00:07.56  elapsed=0:00:07.58     <- FFmpeg believes it delivered 7.56s
final file size:  7.147s of audio        <- the file holds 7.147s
```

The consequence is severe and easy to misread. You speak for 3 seconds, the file
holds 2.5 seconds of it, and playing that back at the declared 16 kHz plays
**~1.20x too fast with the pitch ~20% sharp**. Roughly 17% of consonants is simply
missing. Whisper is then fed sped-up speech and returns garbage, which looks like a
model problem but is not one.

It is not a resampling artifact: the shortfall is identical with no `-ar` at all,
and `-thread_queue_size` / `-fflags nobuffer` do not change it.

**This is why capture no longer uses FFmpeg.** The daemon now drives the Core Audio
device IOProc directly (`daemon/src/audio/coreaudio_capture.cpp`), which delivers 99.9-101.2%
of wall clock with an exact frame count per callback. FFmpeg remains available as
`audio.backend: "ffmpeg"` for fallback use.

### Two API traps on current macOS

Both cost real debugging time and are easy to repeat.

**A HAL output unit's input callback returns no data.** Configuring
`kAudioUnitSubType_HALOutput` with input on bus 1 and
`kAudioOutputUnitProperty_SetInputCallback` looks correct and compiles, but on
macOS 26 and later the callback is invoked with a **null** `ioData` every time. The
callback fires at the right cadence and delivers silence, so nothing errors.
`AudioUnitRender` on the input bus is not an alternative: it returns
`kAudio_ParamError` (-50). Use `AudioDeviceCreateIOProcID` + `AudioDeviceStart`
instead, which also allows selecting a specific device.

**`AudioConverterFillComplexBuffer` truncates unless you signal end-of-input
correctly.** Returning `kAudioConverterErr_InvalidInputSize` from the input
callback makes the converter silently discard the frames it is still holding.
Measured with 1 second of input at 16 kHz:

| end-of-input signal | result | ratio |
| --- | --- | --- |
| `kAudioConverterErr_InvalidInputSize` | 7424 frames | 0.464 (3.6% short) |
| `noErr` with `*ioNumberDataPackets = 0` | 8000 frames | 0.500 (exact) |

Returning `noErr` with a packet count of zero makes the converter flush its tail.
A 3.6% shortfall in both directions is enough to drift a whole recording fast, so
this matters even when the source rate is correct.

---

## 1. avfoundation Requires GUI Session

**The single most important thing to know:** macOS's `avfoundation` audio framework (used by FFmpeg for microphone input) requires the capturing process to be in the user's active GUI session.

### What This Means

- A process started from Terminal (foreground or `&`) retains GUI session access.
- A process detached via `nohup` loses GUI session access.
- A process launched by `launchd` as a background agent may or may not retain access depending on the macOS version and configuration.

### Symptom

FFmpeg captures only ~0.5-0.8 seconds of audio regardless of how long recording runs. The process doesn't error — it just starves after the initial buffer drains.

### Why This Happens

macOS Core Audio / AVFoundation ties audio device access to the process's session. When a process is detached from the controlling terminal and GUI session (via `nohup`), the OS revokes or limits access to audio input devices. The FFmpeg process doesn't crash — it simply stops receiving audio data.

### How to Diagnose

1. Run FFmpeg directly in the terminal: `ffmpeg -f avfoundation -i ":0" -t 3 -ar 16000 -ac 1 -f s16le - | wc -c` → should produce ~96000 bytes (3 seconds × 16000 × 2 bytes).
2. Run the same command via a forked child process with detached session → may produce ~16000 bytes (0.1 seconds).
3. Compare: if #2 is dramatically less than #1, you have the session detachment issue.

### The Fix

Never use `nohup` to start the daemon. Use:
```bash
./build/daemon/saxdictationd &        # keeps GUI session
./build/daemon/saxdictationd & disown # keeps GUI session, detaches from terminal
```

Not:
```bash
nohup ./build/daemon/saxdictationd &  # loses GUI session ← BAD
```

### Workaround for Background Operation

If the daemon must run in the background (e.g., as a launchd agent), consider:
1. Using a helper binary that runs in the foreground and is supervised by launchd.
2. Using `CGSession` status checks to verify GUI session access before recording.
3. Running the daemon as a foreground process controlled by a wrapper.

---

## 2. FFmpeg avfoundation Device Names

The `:N` syntax in `-f avfoundation -i ":N"` refers to device index, but the mapping is not obvious:

```bash
ffmpeg -f avfoundation -list_devices true -i "" 2>&1
```

Typical output on a MacBook Pro:
```
AVFoundation audio devices:
[0] MacBook Pro Microphone
[1] locked inbuilt microphone
```

**Notes:**
- `:0` is usually the default/pro microphone.
- Some Macs show `iPhone Microphone` as `[0]` (virtual device from iPhone Cellular).
- The device list changes based on connected peripherals (USB mics, Bluetooth headsets, etc.).
- Device indices can shift between reboots. Don't hardcode device indices in production code.

### How the Daemon Selects a Microphone

The daemon does not use these indices. It stores the CoreAudio device
identifier from `list_audio_devices` in `audio.input_device`, then resolves it to
a device *name* when building the FFmpeg argument, because avfoundation accepts a
name in the audio half of the input spec and names survive reordering in a way
that indices do not. An empty identifier means "follow the system default", which
is passed as `:0`.

Use the IPC commands rather than editing the config by hand:

```bash
saxdictationctl list-audio-devices      # ids, names, and which one is the default
saxdictationctl set-input-device <id>   # pin one microphone
saxdictationctl set-input-device default  # follow the system again
```

The menu bar app exposes the same choice as the **Microphone** picker in
Settings → Audio.

A device that has been unplugged cannot be resolved, so the daemon falls back to
the system default rather than failing to record. The `set_input_device` command
rejects an unknown id up front instead, so a stale preference is reported
instead of silently ignored.

### Testing Different Devices

```bash
# Test device :0
ffmpeg -f avfoundation -i ":0" -t 2 -ar 16000 -ac 1 -f s16le - 2>/dev/null | wc -c

# Test device :1
ffmpeg -f avfoundation -i ":1" -t 2 -ar 16000 -ac 1 -f s16le - 2>/dev/null | wc -c
```

---

## 3. TCC (Transparency, Consent, and Control) and Microphone

### How macOS Grants Mic Access

macOS uses TCC to control microphone access. When a process first attempts to use the microphone, macOS:
1. Checks TCC database for prior consent.
2. If no consent exists, shows a permission dialog (requires GUI session).
3. If consent is granted, records it in TCC database.

### Unsigned Binaries

The daemon binary (`saxdictationd`) is not codesigned (in development). This affects TCC behavior:
- First mic access from Terminal: macOS may auto-grant (current session).
- First mic access from a detached process: macOS may silently deny (no GUI dialog).
- After a reboot: permissions may need to be re-granted.

### Checking TCC Status

```bash
# Check if the binary has mic permission
sqlite3 ~/Library/Application\ Support/com.apple.TCC/TCC.db \
  "SELECT * FROM access WHERE service = 'kTCCServiceMicrophone';"

# Note: System TCC db at /Library/Application\ Support/com.apple.TCC/TCC.db requires sudo
```

### Resetting TCC

```bash
# Reset mic permissions (will prompt again)
tccutil reset Microphone
```

---

## 4. FFmpeg stderr Noise During Daemon Shutdown

When the daemon stops, it kills the FFmpeg subprocess with SIGTERM. FFmpeg prints stderr messages:
```
[aost#0:0/pcm_s16le @ 0x...] Error submitting a packet to the muxer: Broken pipe
[out#0/s16le @ 0x...] Error muxing a packet
[out#0/s16le @ 0x...] Task finished with error code: -32 (Broken pipe)
Exiting normally, received signal 15.
```

These are expected during normal shutdown — FFmpeg is being killed while writing to a pipe that no longer has a reader. They are not errors in the daemon's operation.

### Resolution

FFmpeg stderr is redirected to `/dev/null` in `audio_capture.cpp` since audio data flows through stdout, not stderr. Real FFmpeg errors (device not found, permission denied) will cause the pipe to close and the daemon to detect 0 bytes of audio, reporting `audio_capture_failed`.

---

## 5. Core Audio Format Details on macOS

The avfoundation device typically outputs:
- **Format:** pcm_f32le (32-bit float, little-endian)
- **Sample rate:** 48000 Hz (native device rate)
- **Channels:** mono (if configured)

FFmpeg converts this to the requested format (16000 Hz, mono, s16le). The conversion happens inside FFmpeg.

### Why 48000 Hz Input → 16000 Hz Output

Whisper.cpp expects 16kHz audio. FFmpeg handles the resampling from the device's native 48kHz to 16kHz. This is transparent but uses CPU cycles. There's no way to avoid this since macOS audio devices output at their native rate.

---

## 6. Whisper `[BLANK_AUDIO]` and `[Music]` Tags

Whisper outputs special tokens for non-speech audio:
- `[BLANK_AUDIO]` — Silence or near-silence (from whisper.cpp Python wrapper)
- `[Music]` — Detected music
- `[footsteps]`, `[door squeaking]`, `[static]` — Environmental sounds

These are NOT errors — they're Whisper's interpretation of audio that isn't human speech. The C++ engine in saxon does not filter these out (unlike the Python wrapper which strips `[BLANK_AUDIO]`).

---

## 7. Process Management Best Practices on macOS

### Starting the Daemon

```bash
# Best for development:
./build/daemon/saxdictationd &

# Best for "run once and detach":
./build/daemon/saxdictationd & disown

# NEVER for audio capture:
nohup ./build/daemon/saxdictationd &
```

### Stopping the Daemon

```bash
# Graceful shutdown via IPC
SAXDICTATIOND_SOCKET=/tmp/saxdictationd.sock ./build/daemon/saxdictationctl shutdown

# Force kill (only if unresponsive)
pkill -9 -f saxdictationd
rm /tmp/saxdictationd.sock
```

### Checking if Daemon is Running

```bash
# Check process
ps aux | grep saxdictationd | grep -v grep

# Check socket
ls -la /tmp/saxdictationd.sock

# Check via IPC
SAXDICTATIOND_SOCKET=/tmp/saxdictationd.sock ./build/daemon/saxdictationctl status
```

---

## 8. Testing Pipeline Without Microphone

For CI, headless environments, or when no mic is available, test the full pipeline using a sample audio file:

```bash
python3 build/verify-local.py
```

This script:
1. Creates a temporary config with a file-based audio source
2. Starts the daemon with the JFK sample WAV
3. Loads the Whisper Medium model
4. Records (from file) and transcribes
5. Verifies the output contains expected text
6. Cleans up temporary files

For manual testing with a specific WAV file:
```bash
# Create a config that reads from a file
cat > /tmp/test-config.json << 'EOF'
{
  "daemon": { "socket_path": "/tmp/saxdictationd-test.sock" },
  "audio": {
    "sample_rate": 16000, "channels": 1, "format": "s16",
    "ffmpeg_path": "/tmp/capture-ffmpeg.sh",
    "input_device": null
  },
  "whisper": {
    "model_dir": "/Users/nashsak/whisper.cpp/models",
    "language": "en", "threads": 4
  },
  "models": [{"name": "Whisper Medium", "path": "ggml-medium.bin"}],
  "history": { "database_path": "/tmp/test-history.db" }
}
EOF

# Create the capture script (overrides avfoundation with file input)
cat > /tmp/capture-ffmpeg.sh << 'EOF'
#!/bin/sh
exec /opt/homebrew/bin/ffmpeg -loglevel error -i "/path/to/audio.wav" -ar 16000 -ac 1 -f s16le -
EOF
chmod +x /tmp/capture-ffmpeg.sh

# Run
./build/daemon/saxdictationd --config /tmp/test-config.json
```

---

## 9. Whisper Model Size and GPU Memory

On Apple Silicon Macs, Whisper models use Metal GPU acceleration. Model sizes and GPU memory requirements:

| Model | Size | GPU Memory | Transcription Quality |
|-------|------|-----------|---------------------|
| tiny | 39 MB | ~77 MB | Fast, lower accuracy |
| small | 155 MB | ~155 MB | Good balance |
| medium | 1.5 GB | ~1.5 GB | Best balance |
| large-v3 | 2.9 GB | ~2.9 GB | Best quality, slowest |

The daemon loads models into GPU memory on first use. Initial load takes 1-3 seconds; subsequent loads are near-instant if warm mode is enabled.

### Checking GPU Availability

The daemon logs show GPU details on model load:
```
ggml_metal_device_init: GPU name: MTL0 (Apple M1 Pro)
whisper_backend_init_gpu: using MTL0 backend
```

If you see `tensor API disabled`, your Mac is pre-M5 (older Metal API).

---

## 10. Debugging Audio Capture Issues

### Step 1: Test FFmpeg Directly
```bash
ffmpeg -f avfoundation -i ":0" -t 3 -ar 16000 -ac 1 -f s16le - 2>/dev/null | wc -c
# Expected: ~96000 (3 seconds × 16000 Hz × 2 bytes)
```

### Step 2: Test as Forked Child Process
Write a small C++ program that forks and execs FFmpeg into a pipe, then reads for 5 seconds. Compare byte count.

### Step 3: Check Session Attachment
```bash
# Check if your process is in the GUI session
python3 -c "import subprocess; print(subprocess.check_output(['python3', '-c', 'import Quartz; print(Quartz.CGSessionCopyCurrentDictionary())']).decode())"
```

### Step 4: Check for Permission Issues
```bash
# System log for audio-related errors
log show --predicate 'subsystem == "com.apple.audio"' --last 60s 2>/dev/null | tail -20
```

### Step 5: Capture and Inspect Audio
Record to a raw file and convert to WAV for inspection:
```bash
ffmpeg -f avfoundation -i ":0" -t 5 -ar 16000 -ac 1 -f s16le /tmp/capture.raw
# Then inspect:
python3 -c "
import struct
with open('/tmp/capture.raw', 'rb') as f:
    data = f.read()
samples = struct.unpack(f'{len(data)//2}h', data)
non_zero = sum(1 for s in samples if s != 0)
print(f'Samples: {len(samples)}, Non-zero: {non_zero}/{len(samples)} ({100*non_zero/len(samples):.1f}%)')
print(f'Peak amplitude: {max(abs(s) for s in samples)}')
"
```
