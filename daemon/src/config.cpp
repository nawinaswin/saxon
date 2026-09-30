#include "config.h"
#include <cctype>
#include <fstream>
#include <sstream>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <pwd.h>
#endif

namespace saxon {

std::string resolveModelPath(const WhisperConfig& whisper_config, const ModelConfig& model) {
    if (model.path.empty()) return {};
    if (model.path[0] == '/') return model.path;
    if (whisper_config.model_dir.empty()) return model.path;
    return whisper_config.model_dir + "/" + model.path;
}

std::string Config::expandPath(const std::string& path) {
    if (path.empty()) return path;

    if (path[0] == '~') {
        const char* home = std::getenv("HOME");
        if (!home) {
#ifdef _WIN32
            char user_home[MAX_PATH];
            if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_PROFILE, NULL, 0, user_home))) {
                home = user_home;
            }
#endif
        }
        if (home) {
            return std::string(home) + path.substr(1);
        }
    }
    return path;
}

DaemonConfig Config::loadDefault() {
    DaemonConfig config;

    const char* home = std::getenv("HOME");
    if (home) {
        std::string app_support = expandPath("~/Library/Application Support/Saxon");
        config.history.database_path = app_support + "/history.db";
        config.whisper.model_dir = app_support + "/models";
        config.log_path = expandPath("~/Library/Logs/saxdictationd.log");
    }

    config.models = {
        {"tiny", "ggml-tiny.bin", "Fastest, lowest accuracy"},
        {"Whisper Small", "ggml-small.bin", "Fast, lower accuracy"},
        {"Whisper Medium", "ggml-medium.bin", "Balanced speed and accuracy"},
        {"Whisper Large", "ggml-large-v3.bin", "Best accuracy, slower"}
    };

    return config;
}

DaemonConfig Config::load(const std::string& config_path) {
    DaemonConfig config = loadDefault();

    std::ifstream file(config_path);
    if (!file.is_open()) {
        return config;
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string json = buffer.str();

    config = parseJson(json);
    config.config_path = expandPath(config_path);
    return config;
}

std::string Config::jsonQuote(const std::string& value) {
    std::string result = "\"";
    for (char c : value) {
        switch (c) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default: result += c;
        }
    }
    return result + "\"";
}

bool Config::replaceSetting(std::string& json,
                            const std::string& section,
                            const std::string& key,
                            const std::string& json_value) {
    const std::string quoted_key = "\"" + key + "\"";
    const std::string replacement = quoted_key + ": " + json_value;

    size_t pos = json.find(quoted_key);
    if (pos != std::string::npos) {
        size_t colon = json.find(':', pos + quoted_key.size());
        if (colon == std::string::npos) return false;
        size_t first = json.find_first_not_of(" \t\r\n", colon + 1);
        if (first == std::string::npos) return false;

        // Replace the existing scalar, whether it is a number, a bareword, or
        // a quoted string.
        size_t last = first;
        if (json[first] == '"') {
            last = json.find('"', first + 1);
            if (last == std::string::npos) return false;
            last += 1;
        } else {
            while (last < json.size() && (isdigit(static_cast<unsigned char>(json[last])) ||
                                          json[last] == '-' || json[last] == '+' ||
                                          json[last] == '.' || isalpha(static_cast<unsigned char>(json[last])))) {
                ++last;
            }
        }
        if (last == first) return false;
        json.replace(first, last - first, json_value);
        return true;
    }

    if (section.empty()) return false;
    const std::string quoted_section = "\"" + section + "\"";
    size_t section_pos = json.find(quoted_section);
    if (section_pos != std::string::npos) {
        size_t colon = json.find(':', section_pos + quoted_section.size());
        if (colon == std::string::npos) return false;
        size_t brace = json.find('{', colon);
        if (brace == std::string::npos) return false;
        json.insert(brace + 1, "\n    " + replacement + ",");
        return true;
    }

    size_t close = json.find_last_of('}');
    if (close == std::string::npos) return false;
    std::string addition = ",\n  " + quoted_section + ": {\n    " + replacement + "\n  }";
    json.insert(close, addition);
    return true;
}

bool Config::updateSetting(const std::string& config_path,
                           const std::string& section,
                           const std::string& key,
                           const std::string& json_value) {
    if (config_path.empty()) return false;

    std::ifstream file(config_path);
    if (!file.is_open()) return false;
    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string json = buffer.str();

    if (!replaceSetting(json, section, key, json_value)) return false;

    std::ofstream out(config_path, std::ios::trunc);
    if (!out.is_open()) return false;
    out << json;
    return out.good();
}

DaemonConfig Config::parseJson(const std::string& json) {
    DaemonConfig config = loadDefault();

    auto readPath = [&json](const std::string& key, std::string& destination) {
        size_t pos = json.find("\"" + key + "\"");
        if (pos == std::string::npos) return;
        size_t colon = json.find(':', pos + key.size() + 2);
        if (colon == std::string::npos) return;
        size_t first = json.find_first_not_of(" \t\r\n", colon + 1);
        if (first == std::string::npos || json[first] != '"') return;
        size_t last = json.find('"', first + 1);
        if (last != std::string::npos) {
            destination = expandPath(json.substr(first + 1, last - first - 1));
        }
    };
    readPath("model_dir", config.whisper.model_dir);
    readPath("database_path", config.history.database_path);
    readPath("selected_model", config.model_management.selected_model);

    // The input device is an identifier, not a path, so it is read without
    // the tilde expansion the path settings above go through.
    if (size_t device_pos = json.find("\"input_device\""); device_pos != std::string::npos) {
        size_t colon = json.find(':', device_pos);
        size_t first = colon == std::string::npos ? std::string::npos :
                       json.find_first_not_of(" \t\r\n", colon + 1);
        // A null or absent value means the system default, which the daemon
        // already represents as an empty id.
        if (first != std::string::npos && json[first] == '"') {
            size_t last = json.find('"', first + 1);
            if (last != std::string::npos) {
                config.audio.input_device = json.substr(first + 1, last - first - 1);
            }
        }
    }

    if (json.find("\"socket_path\"") != std::string::npos) {
        size_t pos = json.find("\"socket_path\"");
        size_t start = json.find(':', pos);
        size_t quote1 = json.find('"', start + 1);
        size_t quote2 = json.find('"', quote1 + 1);
        if (quote1 != std::string::npos && quote2 != std::string::npos) {
            config.socket_path = json.substr(quote1 + 1, quote2 - quote1 - 1);
        }
    }

    if (json.find("\"ffmpeg_path\"") != std::string::npos) {
        size_t pos = json.find("\"ffmpeg_path\"");
        size_t start = json.find(':', pos);
        size_t quote1 = json.find('"', start + 1);
        size_t quote2 = json.find('"', quote1 + 1);
        if (quote1 != std::string::npos && quote2 != std::string::npos) {
            config.audio.ffmpeg_path = json.substr(quote1 + 1, quote2 - quote1 - 1);
        }
    }

    if (json.find("\"sample_rate\"") != std::string::npos) {
        size_t pos = json.find("\"sample_rate\"");
        size_t start = json.find(':', pos);
        config.audio.sample_rate = std::stoi(json.substr(start + 1));
    }

    if (json.find("\"language\"") != std::string::npos) {
        size_t pos = json.find("\"language\"");
        size_t start = json.find(':', pos);
        size_t quote1 = json.find('"', start + 1);
        size_t quote2 = json.find('"', quote1 + 1);
        if (quote1 != std::string::npos && quote2 != std::string::npos) {
            config.whisper.language = json.substr(quote1 + 1, quote2 - quote1 - 1);
        }
    }

    if (json.find("\"warm_mode\"") != std::string::npos) {
        size_t pos = json.find("\"warm_mode\"");
        size_t start = json.find(':', pos);
        size_t value = json.find_first_not_of(" \t\r\n", start + 1);
        config.model_management.warm_mode = value != std::string::npos && json.compare(value, 4, "true") == 0;
    }

    if (json.find("\"inactivity_timeout_seconds\"") != std::string::npos) {
        size_t pos = json.find("\"inactivity_timeout_seconds\"");
        size_t start = json.find(':', pos);
        config.model_management.inactivity_timeout_seconds = std::stoi(json.substr(start + 1));
    }

    if (json.find("\"max_models_on_disk\"") != std::string::npos) {
        size_t pos = json.find("\"max_models_on_disk\"");
        size_t start = json.find(':', pos);
        try {
            int value = std::stoi(json.substr(start + 1));
            if (value > 0) config.model_management.max_models_on_disk = value;
        } catch (...) {
            // Keep the default when the value is not a plain integer.
        }
    }

    if (json.find("\"retention_days\"") != std::string::npos) {
        size_t pos = json.find("\"retention_days\"");
        size_t start = json.find(':', pos);
        try {
            int value = std::stoi(json.substr(start + 1));
            if (value >= 0) config.history.retention_days = value;
        } catch (...) {
        }
    }

    if (json.find("\"retention_count\"") != std::string::npos) {
        size_t pos = json.find("\"retention_count\"");
        size_t start = json.find(':', pos);
        try {
            int value = std::stoi(json.substr(start + 1));
            if (value >= 0) config.history.retention_count = value;
        } catch (...) {
        }
    }

    if (json.find("\"retention_mode\"") != std::string::npos) {
        size_t pos = json.find("\"retention_mode\"");
        size_t start = json.find(':', pos);
        size_t quote1 = json.find('"', start + 1);
        size_t quote2 = quote1 == std::string::npos ? std::string::npos : json.find('"', quote1 + 1);
        if (quote2 != std::string::npos) {
            std::string mode = json.substr(quote1 + 1, quote2 - quote1 - 1);
            // Anything other than the two supported policies keeps the default.
            if (mode == "days" || mode == "count") config.history.retention_mode = mode;
        }
    }

    if (json.find("\"retain_audio\"") != std::string::npos) {
        size_t pos = json.find("\"retain_audio\"");
        size_t start = json.find(':', pos);
        size_t value = json.find_first_not_of(" \t\r\n", start + 1);
        config.history.retain_audio = value != std::string::npos && json.compare(value, 4, "true") == 0;
    }

    return config;
}

}
