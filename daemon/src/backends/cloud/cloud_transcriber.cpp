#include "backends/cloud/cloud_transcriber.h"

namespace saxon {
void CloudTranscriber::configure(const CloudConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = config;
}

CloudConfig CloudTranscriber::config() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

bool CloudTranscriber::isConfigured() const {
    CloudConfig current = config();
    return current.enabled && !current.api_key.empty() &&
           !cloudTranscriptionEndpoint(current.provider, current.base_url).empty();
}

TranscriptionResult CloudTranscriber::transcribe(const std::vector<int16_t>& samples, int sample_rate) {
    // Snapshot the settings so a request that is already in flight is not
    // changed halfway through by the settings window.
    CloudConfig current = config();
    return transcribeOverCloud(current, samples, sample_rate);
}

}
