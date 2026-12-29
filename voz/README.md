# Voz endpoint (evaluation)

Standalone CLI for [Voz](https://github.com/Desert-Ant-Labs/desert-ant-core/blob/main/docs/models/voz.md),
Desert Ant Labs' on-device speech recognition, running on **Core ML / the
Apple Neural Engine**. This is a separate endpoint for evaluating the
model, plus the `vozd` helper used by Saxon's local engine selector.

## Requirements

- macOS 15+ (the Core ML models need it)
- Swift 6.2+ / Xcode 26+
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
Engine; every later load takes ~0.2 s. The downloaded model stays cached, though
the SDK may still make license usage requests as described in the repository's
[third-party notices](../THIRD_PARTY_NOTICES.md).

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
transcribed. Performance depends on the Mac and model version.

## Notes from the Voz docs

- 25 languages, no language detection; unsupported languages come back
  as fluent text that is wrong. Use Ear (also in desert-ant-core) first
  if the language is unknown.
- Word starts are accurate (~83 ms); word ends are estimates. All
  timestamps land on 80 ms frames.
- The model is 467 MB and is cached in the platform cache directory,
  shared with any other app using the SDK.
- Voz is licensed under the [Desert Ant Labs Source-Available License 1.0](https://license.desertant.com/1.0), not an open-source license. The terms include a usage threshold and require visible attribution. See [Third-party notices](../THIRD_PARTY_NOTICES.md) before using or shipping the helper.

## Test in Saxon

From the repository root, run `make all voz` and `./scripts/install.sh`, then
relaunch Saxon. For a faster development helper build, use
`VOZ_BUILD_CONFIGURATION=debug make voz`.

Select **Models → Local Engine → Voz**. The helper uses the same cached model
as the standalone CLI; **Download Voz Model** prepares it if necessary. Start
with **Copy When Done**, record a short sentence, stop, and check History.
Then enable **Type As You Go** and dictate into a blank text document. Typing
needs Accessibility access for the installed `saxdictationd` process.

`make test` includes a fake-helper test covering pipe communication, JSON
responses, helper exit, and the final streaming audio chunk. It never injects
real keystrokes. To check the Swift helper against an already-cached model:

```bash
python3 scripts/tests/test_voz_helper.py build/voz/vozd voz/sample-speech-10m.wav
```

This uses only the first eight seconds of the sample, without downloading,
opening the microphone, or typing into another app.
