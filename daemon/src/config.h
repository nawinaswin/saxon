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

    struct AudioConfig {
        int sample_rate = 16000;
        int channels = 1;
        std::string format = "s16";
        std::string ffmpeg_path = "ffmpeg";
        std::string input_device;
    } audio;

    WhisperConfig whisper;

    std::vector<ModelConfig> models;

    struct ModelManagementConfig {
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
};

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
