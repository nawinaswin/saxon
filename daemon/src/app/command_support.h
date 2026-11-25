#pragma once
#include "ipc/json_fields.h"
#include "audio/audio_capture_diagnostics.h"
#include "models/model_manager.h"
#include "storage/transcription_store.h"

namespace saxon {
std::string stateToString(ModelState state);
std::string cloudProviderLabel(const std::string& provider);
std::string cloudSettingsJson(const DaemonConfig::CloudConfig& config);
std::string captureDiagnosticsJson(const AudioCaptureDiagnostics& report);
std::string entryJson(const TranscriptionEntry& entry);
inline constexpr const char* kStreamingInProgress =
    "A model cannot be changed while a stream is running";
}
