#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "config.h"
#include "whisper_engine.h"

namespace saxon {

// One provider's entry in the settings picker. Every provider speaks the same
// OpenAI-compatible multipart endpoint, so a provider is a name and a default
// base URL, and anything else is reached by typing a URL of its own.
struct CloudProvider {
    std::string id;
    std::string label;
    std::string default_base_url;
};

const std::vector<CloudProvider>& cloudProviders();

// The URL a transcription is posted to: the explicit base_url when one is set,
// otherwise the provider's default. A trailing slash is trimmed first so the
// endpoint path is appended exactly once. Returns empty when neither source
// names a usable URL, which is the normal state for "custom" without one.
std::string cloudTranscriptionEndpoint(const std::string& provider, const std::string& base_url);

// The model for a recording of `seconds` length. Longer than the configured
// threshold and the accuracy-first model is used instead of the fast one.
std::string cloudModelForDuration(const CloudConfig& config, int seconds);

// The multipart/form-data body of a transcription request. Kept apart from the
// network call so the exact bytes that go on the wire can be inspected.
std::string buildTranscriptionBody(const std::string& boundary,
                                   const std::vector<uint8_t>& audio,
                                   const std::string& model,
                                   const std::string& prompt);

// Read the `text` field out of an OpenAI-compatible response body, or report
// the provider's own error message when the request was refused.
TranscriptionResult parseTranscriptionResponse(const std::string& body, int status_code);

// POST an already-encoded WAV to the provider named by `config`.
TranscriptionResult sendTranscriptionRequest(const CloudConfig& config,
                                             const std::vector<uint8_t>& wav);

// Encode the samples as WAV and send them. The result reuses the local
// transcription shape so callers treat both engines the same way.
TranscriptionResult transcribeOverCloud(const CloudConfig& config,
                                        const std::vector<int16_t>& samples,
                                        int sample_rate);

// Holds the cloud settings the daemon is currently running with. The settings
// can be replaced while a request is in flight, so reads and writes are
// serialised and a request works from the snapshot it started with.
class CloudTranscriber {
public:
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
