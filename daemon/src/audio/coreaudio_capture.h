#pragma once

#include "audio/capture_backend.h"

namespace saxon {

// AudioUnit-backed capture. Returns nullptr on platforms without Core Audio, so
// the caller can fall back to FFmpeg.
std::unique_ptr<CaptureBackend> makeCoreAudioCapture();

}
