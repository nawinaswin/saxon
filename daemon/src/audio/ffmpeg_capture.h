#pragma once

#include "audio/capture_backend.h"

namespace saxon {

// FFmpeg/avfoundation capture, kept as a fallback backend.
std::unique_ptr<CaptureBackend> makeFFmpegCapture();

}
