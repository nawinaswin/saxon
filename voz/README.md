# Voz endpoint (evaluation)

Standalone CLI for [Voz](https://github.com/Desert-Ant-Labs/desert-ant-core/blob/main/docs/models/voz.md),
Desert Ant Labs' on-device speech recognition, running on **Core ML / the
Apple Neural Engine**. This is a separate endpoint for evaluating the
model before wiring it into the Saxon app as a transcription option.

## Requirements

- macOS 15+ (the Core ML models need it)
- Swift 6.2+ / Xcode 26+ (this machine: Swift 6.4, Xcode 27)
- Apple silicon for Neural Engine performance (Intel Macs run Core ML on
  the CPU/GPU and will be much slower)

## Build and run

```bash
cd voz
swift build

# Download the 467 MB model first, with progress (one time):
swift run voz --download

# Transcribe any audio file:
swift run voz path/to/recording.wav
swift run voz path/to/recording.m4a --words
```

The built binary is at `.build/debug/voz`. The first load after a
download takes 10-30 s while Core ML prepares the model for the Neural
Engine; every later load takes ~0.2 s. Subsequent runs need no network.

## Output

```
transcript: the transcript text
words: 137
      0.080  the
      0.240  quick
      …
load 0.21 s · transcribe 1.83 s · 328.4x realtime (Neural Engine)
```

The realtime factor is how many times faster than realtime the audio was
transcribed; on the Neural Engine, 10 minutes of audio runs in about
2 s on an M1 and under 1 s on an M3 Ultra (per the upstream docs).

## Notes from the Voz docs

- 25 languages, no language detection; unsupported languages come back
  as fluent text that is wrong. Use Ear (also in desert-ant-core) first
  if the language is unknown.
- Word starts are accurate (~83 ms); word ends are estimates. All
  timestamps land on 80 ms frames.
- The model is 467 MB and is cached in the platform cache directory,
  shared with any other app using the SDK.
- License: Desert Ant Labs Source-Available License 1.0
  (license.desertant.com/1.0) — free for most apps, commercial license
  at scale. Check before shipping in Saxon.

## Next step (if it performs as promised)

Add Voz as a transcription engine option in the daemon alongside
whis.cpp (local) and the cloud providers, behind the existing engine
switch: a `voz` engine in `engine` config, an IPC command to
transcribe the pending recording with Voz, and an option in the app's
model/cloud settings. The pending recording already lives in the daemon
(`getCapturedAudio()`), so a `transcribe-samples`-style path with the
raw PCM at `voz.sampleRate` would avoid a file round-trip.
