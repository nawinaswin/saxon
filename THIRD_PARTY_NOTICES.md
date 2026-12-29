# Third-party notices

The MIT license in [`LICENSE`](LICENSE) applies to Saxon-authored source. It
does not replace the terms of separately licensed dependencies, model files, or
external tools.

## Voz and Desert Ant Labs

The Voz helper uses `desert-ant-core` 3.6.0, pinned in
[`voz/Package.resolved`](voz/Package.resolved). Voz and its SDK are licensed
under the [Desert Ant Labs Source-Available License 1.0](https://license.desertant.com/1.0).
This is source-available, not an open-source license. Its terms include a
100,000 monthly active device threshold per model and platform, a visible
"Powered by Desert Ant Labs" credit, and restrictions on using outputs to train
competing models. Review the full license and attribution guide before using or
shipping Voz:

- [License 1.0](https://license.desertant.com/1.0)
- [Attribution guide](https://license.desertant.com/attribution)
- [Voz model card and downloads](https://huggingface.co/desert-ant-labs/voz)

The SDK may send a limited usage signal for license counting. The vendor's
license says this signal does not contain audio, transcripts, or other user
content. The Voz model is downloaded separately and is not included in this
repository.

## whisper.cpp

The daemon can link against a separately built
[whisper.cpp](https://github.com/ggml-org/whisper.cpp) checkout. It is not
vendored here; its upstream project is licensed under MIT. The checkout is
selected with `WHISPER_ROOT` when building.

The MIT notice for the upstream project is:

```text
MIT License

Copyright (c) 2023-2026 The ggml authors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Other dependencies

- Swift package dependencies are pinned in [`voz/Package.resolved`](voz/Package.resolved).
  Their root license and notice files are copied into
  `Contents/Resources/ThirdPartyNotices/` in packaged app builds.
- SQLite and Apple frameworks are provided by the macOS SDK and are not copied
  into this repository.
- FFmpeg is optional, installed separately by the user, and is not bundled by
  the build scripts.
- Whisper and Voz model weights are downloaded from their listed upstream
  sources and are not checked into this repository.
