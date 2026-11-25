#pragma once

#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <chrono>
#include <optional>

namespace saxon {

struct ModelConfig {
    std::string name;
    std::string path;
    std::string description;
};

struct WhisperConfig {
    std::string model_dir;
    std::string language = "en";
    float temperature = 0.0f;
    int max_tokens = 0;
    int threads = 4;
};

// Join a catalog-relative model path onto the configured model directory.
// Absolute paths in the catalog are used unchanged.
std::string resolveModelPath(const WhisperConfig& whisper_config, const ModelConfig& model);

struct DaemonConfig {
    std::string socket_path = "/tmp/saxdictationd.sock";
    std::string log_level = "info";
    std::string log_path;
    // Absolute path this configuration was read from; empty when defaults are used.
    std::string config_path;
    // Global debug switch. Enables the audio rate guard and extra audio
    // telemetry, which cost a little CPU and are otherwise off.
    bool debug = false;

    struct AudioConfig {
        int sample_rate = 16000;
        int channels = 1;
        std::string format = "s16";
        std::string ffmpeg_path = "ffmpeg";
        std::string input_device;
        // "coreaudio" (default) or "ffmpeg". FFmpeg is the fallback for systems
        // where the audio unit cannot be opened.
        std::string backend = "coreaudio";
        // Keep the native input stream open between dictations, discarding all
        // idle samples so the microphone is ready for the next recording.
        bool keep_mic_warm = false;
        // Measure the delivered sample rate against the wall clock and resample
        // it back to sample_rate when it deviates. Implied by daemon.debug.
        bool rate_guard = false;
    } audio;

    WhisperConfig whisper;

    std::vector<ModelConfig> models;

    struct ModelManagementConfig {
        // Gate automatic idle and memory-pressure unloading for both engines.
        bool automatic_memory_management = true;
        bool warm_mode = false;
        int inactivity_timeout_seconds = 300;
        bool auto_reload = true;
        // How many model files may stay in model_dir before the user is over budget.
        int max_models_on_disk = 2;
        // The model the user chose. This is a saved preference, not a claim that
        // the model is resident: whether it is actually loaded is warm mode's
        // decision, plus loading on demand when transcription needs it.
        std::string selected_model;
    } model_management;

    struct HistoryConfig {
        std::string database_path;
        int retention_days = 30;
        int retention_count = 100;
        // "days" or "count": which of the two limits is enforced.
        std::string retention_mode = "days";
        bool retain_audio = false;
    } history;

    // Cloud transcription hands the recording to an OpenAI-compatible speech to
    // text endpoint instead of running it through whisper.cpp. The provider only
    // supplies a default base URL; every field can be overridden, so a custom
    // or self-hosted endpoint is a URL rather than a new provider.
    struct CloudConfig {
        bool enabled = false;
        // "groq", "openai", or "custom". Anything else falls back to "custom",
        // which has no default URL and therefore requires base_url.
        std::string provider = "groq";
        // Overrides the provider default when set. The transcription path is
        // appended to it, so a URL that already ends in the API root is what
        // belongs here.
        std::string base_url;
        std::string api_key;
        std::string model = "whisper-large-v3-turbo";
        // Used instead of model once a recording passes long_recording_seconds.
        std::string long_model = "whisper-large-v3";
        int long_recording_seconds = 1000;
        // Words handed to the provider as context for the transcription.
        std::string prompt;
        int timeout_seconds = 120;
    } cloud;

    // Where a transcription is delivered, and how streaming is paced.
    //
    // "clipboard" is the original behaviour: wait for the whole transcription,
    // copy it, and paste it in one go. "stream" types the text into the focused
    // application as whisper.cpp produces it, and never touches the clipboard or
    // the paste machinery.
    struct TranscriptionConfig {
        std::string output_mode = "clipboard";
        // How much newly captured audio is handed to whisper at a time while
        // streaming. Smaller feels more immediate and costs more CPU per second
        // of speech; larger is cheaper but lags further behind the speaker.
        int stream_chunk_ms = 1000;
        // Legacy setting, accepted for config compatibility. Typing now emits
        // the first hypothesis immediately, without a confirmation delay.
        int stream_commit_ms = 0;
        // Which local engine transcribes: "whisper" (the default)
        // or "voz", which runs in the vozd helper on the Neural
        // Engine. A configured cloud provider still takes
        // precedence over both.
        std::string engine = "whisper";
    } transcription;

    // The Voz recognizer lives in a Swift helper the daemon
    // supervises; only its location is configured here.
    struct VozConfig {
        // Path of the vozd binary. Empty means the one
        // beside the daemon, which is where install.sh
        // puts it.
        std::string helper_path;
        std::string cache_root;
    } voz;
};

// The nested name is spelled often enough that the short one is worth having.
using CloudConfig = DaemonConfig::CloudConfig;
using OutputModeConfig = DaemonConfig::TranscriptionConfig;

class Config {
public:
    static DaemonConfig load(const std::string& config_path);
    static DaemonConfig loadDefault();

    // Rewrite one setting in the config file, preserving every other byte of
    // the document. The setting is replaced in place when the key is already
    // present, added to its section when the section exists, and otherwise
    // appended as a new section. The value must already be JSON encoded.
    static bool updateSetting(const std::string& config_path,
                              const std::string& section,
                              const std::string& key,
                              const std::string& json_value);

    static bool updateIntSetting(const std::string& config_path,
                                 const std::string& section,
                                 const std::string& key,
                                 int value) {
        return updateSetting(config_path, section, key, std::to_string(value));
    }

    static bool updateStringSetting(const std::string& config_path,
                                    const std::string& section,
                                    const std::string& key,
                                    const std::string& value) {
        return updateSetting(config_path, section, key, jsonQuote(value));
    }

    static bool updateBoolSetting(const std::string& config_path,
                                  const std::string& section,
                                  const std::string& key,
                                  bool value) {
        return updateSetting(config_path, section, key, value ? "true" : "false");
    }

    // JSON string literal including the surrounding quotes.
    static std::string jsonQuote(const std::string& value);

private:
    static std::string expandPath(const std::string& path);
    private:
    static DaemonConfig parseJson(const std::string& json);
    static bool replaceSetting(std::string& json,
                               const std::string& section,
                               const std::string& key,
                               const std::string& json_value);
};

}
