#include "cloud_transcriber.h"

#include "audio_file.h"
#include "http_client.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <string>

namespace saxon {

namespace {

// The endpoint every provider in the settings picker uses. It is the
// OpenAI-compatible speech to text path, so a provider differs only in where it
// lives and what it calls the request.
const char* kTranscriptionPath = "/audio/transcriptions";

std::string trimTrailingSlashes(const std::string& url) {
    size_t end = url.size();
    while (end > 0 && url[end - 1] == '/') --end;
    return url.substr(0, end);
}

// A base URL can arrive with the whitespace of a text field still on it, from a
// hand-edited config, or from a client that did not trim.
std::string trimmedSpace(const std::string& value) {
    size_t start = value.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(start, end - start + 1);
}

void appendField(std::string& body,
                 const std::string& boundary,
                 const std::string& name,
                 const std::string& value) {
    body += "--" + boundary + "\r\n";
    body += "Content-Disposition: form-data; name=\"" + name + "\"\r\n\r\n";
    body += value + "\r\n";
}

// A boundary derived from the clock and a counter. It has to be unpredictable
// enough that the audio cannot contain it, and unique enough that two
// recordings in the same process never share one.
std::string newBoundary() {
    static std::atomic<uint64_t> counter{0};
    uint64_t now = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "SaxonFormBoundary%08x%08x",
             static_cast<unsigned>(now & 0xffffffffu),
             static_cast<unsigned>(++counter & 0xffffffffu));
    return buffer;
}

// Read one string field out of a JSON object. Only the escapes a provider
// actually emits are decoded; a backslash sequence that cannot be resolved is
// dropped rather than allowed to corrupt the transcription around it.
bool readJsonString(const std::string& json, const std::string& key, std::string& out) {
    const std::string quoted = "\"" + key + "\"";
    size_t pos = json.find(quoted);
    while (pos != std::string::npos) {
        size_t next = json.find_first_not_of(" \t\r\n", pos + quoted.size());
        if (next != std::string::npos && json[next] == ':') {
            size_t start = json.find_first_not_of(" \t\r\n", next + 1);
            if (start == std::string::npos || json[start] != '"') return false;
            std::string value;
            for (size_t i = start + 1; i < json.size(); ++i) {
                char c = json[i];
                if (c == '"') {
                    out = value;
                    return true;
                }
                if (c != '\\') {
                    value += c;
                    continue;
                }
                if (++i >= json.size()) break;
                switch (json[i]) {
                    case '"': value += '"'; break;
                    case '\\': value += '\\'; break;
                    case '/': value += '/'; break;
                    case 'b': value += '\b'; break;
                    case 'f': value += '\f'; break;
                    case 'n': value += '\n'; break;
                    case 'r': value += '\r'; break;
                    case 't': value += '\t'; break;
                    case 'u': {
                        if (i + 4 >= json.size()) break;
                        unsigned code = 0;
                        bool ok = true;
                        for (int d = 0; d < 4; ++d) {
                            char h = json[i + 1 + d];
                            unsigned digit;
                            if (h >= '0' && h <= '9') digit = h - '0';
                            else if (h >= 'a' && h <= 'f') digit = h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') digit = h - 'A' + 10;
                            else { ok = false; break; }
                            code = code * 16 + digit;
                        }
                        if (!ok) break;
                        i += 4;
                        if (code < 0x80) {
                            value += static_cast<char>(code);
                        } else if (code < 0x800) {
                            value += static_cast<char>(0xc0 | (code >> 6));
                            value += static_cast<char>(0x80 | (code & 0x3f));
                        } else {
                            value += static_cast<char>(0xe0 | (code >> 12));
                            value += static_cast<char>(0x80 | ((code >> 6) & 0x3f));
                            value += static_cast<char>(0x80 | (code & 0x3f));
                        }
                        break;
                    }
                    default: break;
                }
            }
            return false;
        }
        pos = json.find(quoted, pos + 1);
    }
    return false;
}

// The message a provider explains a refusal with. OpenAI-compatible endpoints
// use either {"error":{"message":...}} or {"error":"..."}.
std::string providerErrorMessage(const std::string& body) {
    std::string message;
    if (readJsonString(body, "message", message) && !message.empty()) return message;
    if (readJsonString(body, "error", message) && !message.empty()) return message;
    return {};
}

} // namespace

const std::vector<CloudProvider>& cloudProviders() {
    static const std::vector<CloudProvider> providers = {
        {"groq", "Groq", "https://api.groq.com/openai/v1"},
        {"openai", "OpenAI", "https://api.openai.com/v1"},
        // No default on purpose: custom means the URL is typed in, which also
        // covers self-hosted gateways without adding them as providers.
        {"custom", "Custom", ""},
    };
    return providers;
}

std::string cloudTranscriptionEndpoint(const std::string& provider, const std::string& base_url) {
    std::string root = trimTrailingSlashes(trimmedSpace(base_url));
    if (!root.empty()) {
        return root + kTranscriptionPath;
    }
    for (const auto& known : cloudProviders()) {
        if (known.id == provider && !known.default_base_url.empty()) {
            return known.default_base_url + kTranscriptionPath;
        }
    }
    return {};
}

std::string cloudModelForDuration(const CloudConfig& config, int seconds) {
    if (seconds > config.long_recording_seconds && !config.long_model.empty()) {
        return config.long_model;
    }
    return config.model;
}

std::string buildTranscriptionBody(const std::string& boundary,
                                   const std::vector<uint8_t>& audio,
                                   const std::string& model,
                                   const std::string& prompt) {
    std::string body;
    body.reserve(audio.size() + 512);

    body += "--" + boundary + "\r\n";
    body += "Content-Disposition: form-data; name=\"file\"; filename=\"recording.wav\"\r\n";
    body += "Content-Type: audio/wav\r\n\r\n";
    if (!audio.empty()) {
        body.append(reinterpret_cast<const char*>(audio.data()), audio.size());
    }
    body += "\r\n";

    appendField(body, boundary, "model", model);
    // An empty prompt is left out instead of being sent as an empty string: the
    // providers treat a present blank field as a real (useless) hint.
    if (!prompt.empty()) appendField(body, boundary, "prompt", prompt);

    body += "--" + boundary + "--\r\n";
    return body;
}

TranscriptionResult parseTranscriptionResponse(const std::string& body, int status_code) {
    TranscriptionResult result;

    if (status_code < 200 || status_code >= 300) {
        std::string message = providerErrorMessage(body);
        if (message.empty()) {
            result.error_message = "The provider returned HTTP " + std::to_string(status_code);
        } else {
            result.error_message = message;
        }
        return result;
    }

    std::string text;
    if (!readJsonString(body, "text", text)) {
        result.error_message = "The provider's reply contained no transcription";
        return result;
    }

    // Every provider pads the text with a leading space, which would show up as
    // stray indentation once the text is pasted at the cursor.
    size_t start = text.find_first_not_of(" \t\r\n");
    result.text = start == std::string::npos ? std::string() : text.substr(start);
    result.success = true;
    return result;
}

TranscriptionResult sendTranscriptionRequest(const CloudConfig& config,
                                             const std::vector<uint8_t>& wav) {
    TranscriptionResult result;

    std::string endpoint = cloudTranscriptionEndpoint(config.provider, config.base_url);
    if (endpoint.empty()) {
        result.error_message = "No cloud endpoint is set. Choose a provider or enter a base URL";
        return result;
    }
    if (config.api_key.empty()) {
        result.error_message = "No cloud API key is saved";
        return result;
    }
    if (wav.empty()) {
        result.error_message = "No audio data provided";
        return result;
    }

    std::string boundary = newBoundary();
    HttpRequest request;
    request.url = endpoint;
    request.method = "POST";
    request.timeout_seconds = config.timeout_seconds > 0 ? config.timeout_seconds : 120;
    request.headers = {
        {"Accept", "application/json"},
        {"Content-Type", "multipart/form-data; boundary=" + boundary},
        {"Authorization", "Bearer " + config.api_key},
        {"User-Agent", "Saxon/1.0"},
        // Without this the end of the reply is only visible once the server
        // chooses to hang up.
        {"Connection", "close"},
    };
    request.body = buildTranscriptionBody(boundary, wav, config.model, config.prompt);

    auto start = std::chrono::steady_clock::now();
    HttpResponse response = httpRequest(request);
    auto end = std::chrono::steady_clock::now();
    float duration_ms = std::chrono::duration<float, std::milli>(end - start).count();

    if (!response.error.empty()) {
        result.error_message = response.error;
        result.duration_ms = duration_ms;
        return result;
    }

    TranscriptionResult parsed = parseTranscriptionResponse(response.body, response.status_code);
    parsed.duration_ms = duration_ms;
    return parsed;
}

TranscriptionResult transcribeOverCloud(const CloudConfig& config,
                                        const std::vector<int16_t>& samples,
                                        int sample_rate) {
    TranscriptionResult result;
    if (samples.empty()) {
        result.error_message = "No audio data provided";
        return result;
    }
    if (sample_rate <= 0) sample_rate = 16000;

    // The audio is rewrapped as WAV for the upload. The recording is already
    // 16-bit mono at the provider's rate, so nothing is resampled.
    std::vector<uint8_t> wav = encodeWav(samples, sample_rate);

    int seconds = static_cast<int>(samples.size() / static_cast<size_t>(sample_rate));
    CloudConfig request_config = config;
    request_config.model = cloudModelForDuration(config, seconds);

    return sendTranscriptionRequest(request_config, wav);
}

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
