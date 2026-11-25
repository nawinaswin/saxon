#pragma once

#include "backends/transcription_backend.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "providers/transcription_request.h"


namespace saxon {

// Holds the cloud settings the daemon is currently running with. The settings
// can be replaced while a request is in flight, so reads and writes are
// serialised and a request works from the snapshot it started with.
class CloudTranscriber : public TranscriptionBackend {
public:
    TranscriptionResult transcribe(const std::vector<int16_t>& samples,
                                   const TranscriptionOptions& options) override {
        return transcribe(samples, options.sample_rate);
    }
    void configure(const CloudConfig& config);
    CloudConfig config() const;

    // Enabled, with a key and a resolvable endpoint, so a request can be made.
    bool isConfigured() const;

    TranscriptionResult transcribe(const std::vector<int16_t>& samples, int sample_rate);

private:
    mutable std::mutex mutex_;
    CloudConfig config_;
};

}
