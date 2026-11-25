#include "config/config.h"
#include "ipc/json_response.h"
#include <cctype>
#include <fstream>
#include <sstream>
#include <cstdlib>
#include <utility>
#include <vector>
#include <cstdio>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <pwd.h>
#endif

namespace saxon {

namespace {

// Locate every top-level object with the given name, braces included, in document
// order. A config carrying the same section twice is malformed, but a key written
// into one of the copies should still be found rather than silently dropped, so the
// spans are all reported. The closing brace is matched with a depth counter, which
// is enough for the flat scalar sections this parser deals with, and strings are
// skipped so a brace inside a value cannot end the section early.
std::vector<std::pair<size_t, size_t>> findSectionSpans(const std::string& json,
                                                        const std::string& name) {
    std::vector<std::pair<size_t, size_t>> spans;
    const std::string quoted = "\"" + name + "\"";
    size_t pos = json.find(quoted);
    while (pos != std::string::npos) {
        size_t after = pos + quoted.size();
        size_t next = json.find_first_not_of(" \t\r\n", after);
        if (next != std::string::npos && json[next] == ':') {
            size_t open = json.find('{', next);
            if (open == std::string::npos) return spans;
            int depth = 0;
            bool in_string = false;
            size_t close = std::string::npos;
            for (size_t i = open; i < json.size(); ++i) {
                char c = json[i];
                if (in_string) {
                    if (c == '\\') {
                        ++i;
                    } else if (c == '"') {
                        in_string = false;
                    }
                    continue;
                }
                if (c == '"') {
                    in_string = true;
                } else if (c == '{') {
                    ++depth;
                } else if (c == '}') {
                    if (--depth == 0) {
                        close = i;
                        break;
                    }
                }
            }
            if (close == std::string::npos) return spans;
            spans.emplace_back(open, close + 1);
            pos = json.find(quoted, close + 1);
            continue;
        }
        pos = json.find(quoted, pos + 1);
    }
    return spans;
}

// The document reduced to its top-level settings: every `"key": value` pair at
// nesting depth zero, with the contents of nested objects left out. This is where
// a config that predates the sections keeps its settings, and consulting it rather
// than the whole document is what stops a key sitting in some *other* section from
// standing in for one that is missing.
std::string topLevelScope(const std::string& json) {
    std::string scope;
    // The root object's own keys are the top level, hence starting below zero.
    int depth = -1;
    size_t i = 0;
    while (i < json.size()) {
        const char c = json[i];
        if (c != '"') {
            if (c == '{' || c == '[') {
                ++depth;
            } else if (c == '}' || c == ']') {
                --depth;
            }
            ++i;
            continue;
        }
        const size_t key_end = json.find('"', i + 1);
        if (key_end == std::string::npos) break;
        const size_t colon = json.find_first_not_of(" \t\r\n", key_end + 1);
        if (depth != 0 || colon == std::string::npos || json[colon] != ':') {
            i = key_end + 1;
            continue;
        }
        const size_t start = json.find_first_not_of(" \t\r\n", colon + 1);
        if (start == std::string::npos) break;

        size_t end = start;
        if (json[start] == '"') {
            end = json.find('"', start + 1);
            if (end == std::string::npos) break;
            end += 1;
        } else if (json[start] != '{' && json[start] != '[') {
            while (end < json.size() && json[end] != ',' && json[end] != '}' &&
                   json[end] != ']') {
                ++end;
            }
        }
        // A nested value carries no top-level setting, so only the key is kept.
        scope.append(json, i, key_end - i + 1);
        scope.append(": ");
        if (end > start) scope.append(json, start, end - start);
        scope.push_back('\n');
        i = end > start ? end : key_end + 1;
    }
    return scope;
}

// Read-side twin of the scoping replaceSetting does: a setting is looked up in
// the section that owns it, and only then among the document's own top-level
// keys, which is where a config written before the sections existed keeps them.
// The section comes first so a stale duplicate at the top level cannot outvote the
// value the daemon actually wrote.
std::string lookupScope(const std::string& json, const std::string& name) {
    std::string scope;
    for (const std::pair<size_t, size_t>& span : findSectionSpans(json, name)) {
        scope.append(json, span.first, span.second - span.first);
        scope.push_back('\n');
    }
    scope.append(topLevelScope(json));
    return scope;
}

// Locate the value of `key` inside an already-extracted section body.
size_t sectionKeyColon(const std::string& section, const std::string& key) {
    const std::string quoted = "\"" + key + "\"";
    size_t pos = section.find(quoted);
    while (pos != std::string::npos) {
        size_t next = section.find_first_not_of(" \t\r\n", pos + quoted.size());
        if (next != std::string::npos && section[next] == ':') return next;
        pos = section.find(quoted, pos + 1);
    }
    return std::string::npos;
}

size_t quotedStringEnd(const std::string& text, size_t start) {
    for (size_t i = start + 1; i < text.size(); ++i) {
        if (text[i] == '\\') ++i;
        else if (text[i] == '"') return i;
    }
    return std::string::npos;
}

bool readSectionString(const std::string& section, const std::string& key, std::string& out) {
    size_t colon = sectionKeyColon(section, key);
    if (colon == std::string::npos) return false;
    size_t start = section.find_first_not_of(" \t\r\n", colon + 1);
    if (start == std::string::npos || section[start] != '"') return false;
    const size_t end = quotedStringEnd(section, start);
    if (end == std::string::npos) return false;
    try {
        const std::string object = "{\"value\":" + section.substr(start, end - start + 1) + "}";
        out = JsonReader(object).object().at("value").text;
        return true;
    } catch (const std::exception&) { return false; }
}

bool readSectionBool(const std::string& section, const std::string& key, bool& out) {
    size_t colon = sectionKeyColon(section, key);
    if (colon == std::string::npos) return false;
    size_t start = section.find_first_not_of(" \t\r\n", colon + 1);
    if (start == std::string::npos) return false;
    out = section.compare(start, 4, "true") == 0;
    return true;
}

bool readSectionInt(const std::string& section, const std::string& key, int& out) {
    size_t colon = sectionKeyColon(section, key);
    if (colon == std::string::npos) return false;
    size_t start = section.find_first_not_of(" \t\r\n", colon + 1);
    if (start == std::string::npos) return false;
    size_t end = start;
    if (section[end] == '-' || section[end] == '+') ++end;
    size_t digits = end;
    while (digits < section.size() && isdigit(static_cast<unsigned char>(section[digits]))) ++digits;
    if (digits == end) return false;
    try {
        out = std::stoi(section.substr(start, digits - start));
    } catch (...) {
        return false;
    }
    return true;
}

} // namespace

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
#ifndef SAXON_PROFILE_NAME
#define SAXON_PROFILE_NAME "release"
#endif
    const std::string profile = SAXON_PROFILE_NAME;
    config.socket_path = "/tmp/saxon-" + std::to_string(getuid()) + "-" + profile + "/daemon.sock";
    if (const char* socket = std::getenv("SAXDICTATIOND_SOCKET")) config.socket_path = socket;

    const char* home = std::getenv("HOME");
    if (home) {
        std::string app_support = expandPath("~/Library/Application Support/" + std::string(profile == "dev" ? "Saxon Dev" : "Saxon"));
        config.history.database_path = app_support + "/history.db";
        config.whisper.model_dir = app_support + "/models";
        config.log_path = expandPath("~/Library/Logs/" + std::string(profile == "dev" ? "Saxon Dev" : "Saxon") + "/daemon.log");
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
        throw std::runtime_error("Cannot read configuration file");
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string json = buffer.str();
    const auto fields = JsonReader(json).object();
    auto version = fields.find("schema_version");
    if (version != fields.end() && (version->second.type != JsonValue::Number ||
        (version->second.text != "0" && version->second.text != "1"))) {
        throw std::runtime_error("Unsupported configuration schema version");
    }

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
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char escaped[7];
                    snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned char>(c));
                    result += escaped;
                } else result += c;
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

    // A key name is only ever searched for inside the section that owns it, so
    // `cloud.output_mode` and `transcription.output_mode` stay independent
    // instead of whichever appears first in the document winning both writes.
    // Every copy of the section is searched, so a key already sitting in a second
    // one is updated there rather than duplicated into the first.
    const std::vector<std::pair<size_t, size_t>> spans =
        section.empty() ? std::vector<std::pair<size_t, size_t>>{} : findSectionSpans(json, section);

    size_t pos = std::string::npos;
    if (section.empty()) {
        // A top-level setting has no section to scope it to.
        pos = json.find(quoted_key);
    } else {
        for (const std::pair<size_t, size_t>& span : spans) {
            size_t found = json.find(quoted_key, span.first);
            if (found == std::string::npos || found >= span.second) continue;
            pos = found;
            break;
        }
    }

    if (pos != std::string::npos) {
        size_t colon = json.find(':', pos + quoted_key.size());
        if (colon == std::string::npos) return false;
        size_t first = json.find_first_not_of(" \t\r\n", colon + 1);
        if (first == std::string::npos) return false;

        // Replace the existing scalar, whether it is a number, a bareword, or
        // a quoted string.
        size_t last = first;
        if (json[first] == '"') {
            last = quotedStringEnd(json, first);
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

    if (!spans.empty()) {
        // The section is there but the key is not, so add it to the first copy.
        const bool empty = json.find_first_not_of(" \t\r\n", spans.front().first + 1) == spans.front().second - 1;
        json.insert(spans.front().first + 1, "\n    " + replacement + (empty ? "" : ","));
        return true;
    }
    if (section.empty()) return false;

    size_t close = json.find_last_of('}');
    if (close == std::string::npos) return false;
    const bool empty = json.find_first_not_of(" \t\r\n", json.find('{') + 1) == close;
    std::string addition = std::string(empty ? "" : ",") + "\n  \"" + section + "\": {\n    " + replacement + "\n  }";
    json.insert(close, addition);
    return true;
}

bool Config::updateSetting(const std::string& config_path,
                           const std::string& section,
                           const std::string& key,
                           const std::string& json_value) {
    if (config_path.empty()) return false;
    static std::mutex write_mutex;
    std::lock_guard<std::mutex> lock(write_mutex);

    std::ifstream file(config_path);
    if (!file.is_open()) return false;
    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string json = buffer.str();

    try {
        JsonReader(json).object();
        if (!replaceSetting(json, section, key, json_value)) return false;
        JsonReader(json).object();
    } catch (const std::exception&) { return false; }

    std::string temporary = config_path + ".XXXXXX";
    int fd = mkstemp(temporary.data()); // 0600: cloud credentials are private.
    if (fd < 0) return false;
    size_t offset = 0;
    while (offset < json.size()) {
        ssize_t written = write(fd, json.data() + offset, json.size() - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) break;
        offset += static_cast<size_t>(written);
    }
    bool ok = offset == json.size() && fsync(fd) == 0;
    if (close(fd) != 0) ok = false;
    if (ok) ok = rename(temporary.c_str(), config_path.c_str()) == 0;
    if (!ok) unlink(temporary.c_str());
    return ok;
}

DaemonConfig Config::parseJson(const std::string& json) {
    DaemonConfig config = loadDefault();

    auto readPath = [&json](const std::string& section, const std::string& key, std::string& destination) {
        std::string value;
        if (readSectionString(lookupScope(json, section), key, value) && !value.empty()) destination = expandPath(value);
    };
    readPath("whisper", "model_dir", config.whisper.model_dir);
    readPath("history", "database_path", config.history.database_path);
    readPath("daemon", "socket_path", config.socket_path);
    readPath("audio", "ffmpeg_path", config.audio.ffmpeg_path);
    readSectionString(lookupScope(json, "model_management"), "selected_model", config.model_management.selected_model);
    readSectionString(lookupScope(json, "audio"), "input_device", config.audio.input_device);

    if (json.find("\"sample_rate\"") != std::string::npos) {
        size_t pos = json.find("\"sample_rate\"");
        size_t start = json.find(':', pos);
        config.audio.sample_rate = std::stoi(json.substr(start + 1));
    }

    // "backend" is generic enough that it must not be matched against another
    // section, so it is looked up inside the audio object only.
    if (size_t audio_pos = json.find("\"audio\""); audio_pos != std::string::npos) {
        size_t open = json.find('{', audio_pos);
        size_t close = open == std::string::npos ? std::string::npos : json.find('}', open);
        if (close != std::string::npos) {
            std::string section = json.substr(open, close - open + 1);
            auto readString = [&section](const std::string& key, std::string& destination) {
                size_t pos = section.find("\"" + key + "\"");
                if (pos == std::string::npos) return;
                size_t colon = section.find(':', pos + key.size() + 2);
                if (colon == std::string::npos) return;
                size_t first = section.find_first_not_of(" \t\r\n", colon + 1);
                if (first == std::string::npos || section[first] != '"') return;
                size_t last = section.find('"', first + 1);
                if (last != std::string::npos) {
                    destination = section.substr(first + 1, last - first - 1);
                }
            };
            auto readBool = [&section](const std::string& key, bool& destination) {
                size_t pos = section.find("\"" + key + "\"");
                if (pos == std::string::npos) return;
                size_t colon = section.find(':', pos + key.size() + 2);
                if (colon == std::string::npos) return;
                size_t value = section.find_first_not_of(" \t\r\n", colon + 1);
                if (value == std::string::npos) return;
                destination = section.compare(value, 4, "true") == 0;
            };
            readString("backend", config.audio.backend);
            readBool("rate_guard", config.audio.rate_guard);
            readBool("keep_mic_warm", config.audio.keep_mic_warm);
            if (config.audio.backend != "coreaudio" && config.audio.backend != "ffmpeg") {
                config.audio.backend = "coreaudio";
            }
        }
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

    // The global debug switch lives in the daemon object, matched there so a
    // same-named key elsewhere in the document cannot turn it on by accident.
    if (size_t daemon_pos = json.find("\"daemon\""); daemon_pos != std::string::npos) {
        size_t open = json.find('{', daemon_pos);
        size_t close = open == std::string::npos ? std::string::npos : json.find('}', open);
        if (close != std::string::npos) {
            std::string section = json.substr(open, close - open + 1);
            size_t pos = section.find("\"debug\"");
            if (pos != std::string::npos) {
                size_t colon = section.find(':', pos + 7);
                if (colon != std::string::npos) {
                    size_t value = section.find_first_not_of(" \t\r\n", colon + 1);
                    if (value != std::string::npos) {
                        config.debug = section.compare(value, 4, "true") == 0;
                    }
                }
            }
        }
    }
    // The rate guard is a debugging aid, so the global switch turns it on unless
    // the audio section asked for it explicitly the other way.
    if (config.debug) config.audio.rate_guard = true;

    // Model management reads from its own section, so a same-named key in another
    // section cannot raise or lower the disk limit by accident.
    const std::string models = lookupScope(json, "model_management");
    readSectionBool(models, "automatic_memory_management", config.model_management.automatic_memory_management);

    if (models.find("\"warm_mode\"") != std::string::npos) {
        size_t pos = models.find("\"warm_mode\"");
        size_t start = models.find(':', pos);
        size_t value = models.find_first_not_of(" \t\r\n", start + 1);
        config.model_management.warm_mode = value != std::string::npos && models.compare(value, 4, "true") == 0;
    }

    if (models.find("\"inactivity_timeout_seconds\"") != std::string::npos) {
        size_t pos = models.find("\"inactivity_timeout_seconds\"");
        size_t start = models.find(':', pos);
        config.model_management.inactivity_timeout_seconds = std::stoi(models.substr(start + 1));
    }

    if (models.find("\"max_models_on_disk\"") != std::string::npos) {
        size_t pos = models.find("\"max_models_on_disk\"");
        size_t start = models.find(':', pos);
        try {
            int value = std::stoi(models.substr(start + 1));
            if (value > 0) config.model_management.max_models_on_disk = value;
        } catch (...) {
            // Keep the default when the value is not a plain integer.
        }
    }

    // Retention reads from its own section for the same reason.
    const std::string history = lookupScope(json, "history");

    if (history.find("\"retention_days\"") != std::string::npos) {
        size_t pos = history.find("\"retention_days\"");
        size_t start = history.find(':', pos);
        try {
            int value = std::stoi(history.substr(start + 1));
            if (value >= 0) config.history.retention_days = value;
        } catch (...) {
        }
    }

    if (history.find("\"retention_count\"") != std::string::npos) {
        size_t pos = history.find("\"retention_count\"");
        size_t start = history.find(':', pos);
        try {
            int value = std::stoi(history.substr(start + 1));
            if (value >= 0) config.history.retention_count = value;
        } catch (...) {
        }
    }

    if (history.find("\"retention_mode\"") != std::string::npos) {
        size_t pos = history.find("\"retention_mode\"");
        size_t start = history.find(':', pos);
        size_t quote1 = history.find('"', start + 1);
        size_t quote2 = quote1 == std::string::npos ? std::string::npos : history.find('"', quote1 + 1);
        if (quote2 != std::string::npos) {
            std::string mode = history.substr(quote1 + 1, quote2 - quote1 - 1);
            // Anything other than the two supported policies keeps the default.
            if (mode == "days" || mode == "count") config.history.retention_mode = mode;
        }
    }

    if (history.find("\"retain_audio\"") != std::string::npos) {
        size_t pos = history.find("\"retain_audio\"");
        size_t start = history.find(':', pos);
        size_t value = history.find_first_not_of(" \t\r\n", start + 1);
        config.history.retain_audio = value != std::string::npos && history.compare(value, 4, "true") == 0;
    }

    {
        std::string section = lookupScope(json, "cloud");
        readSectionBool(section, "enabled", config.cloud.enabled);
        readSectionString(section, "provider", config.cloud.provider);
        readSectionString(section, "base_url", config.cloud.base_url);
        readSectionString(section, "api_key", config.cloud.api_key);
        readSectionString(section, "model", config.cloud.model);
        readSectionString(section, "long_model", config.cloud.long_model);
        readSectionString(section, "prompt", config.cloud.prompt);

        // The stored model names are always sent as the multipart form's model
        // field, so an empty one has to fall back to the default rather than
        // asking the provider for nothing.
        if (config.cloud.model.empty()) config.cloud.model = "whisper-large-v3-turbo";
        if (config.cloud.long_model.empty()) config.cloud.long_model = "whisper-large-v3";

        int value = 0;
        if (readSectionInt(section, "long_recording_seconds", value) && value >= 0) {
            config.cloud.long_recording_seconds = value;
        }
        // A zero timeout would fail every request before it left the machine, so
        // it is treated as "not set" rather than honoured.
        if (readSectionInt(section, "timeout_seconds", value) && value > 0) {
            config.cloud.timeout_seconds = value;
        }
    }

    {
        std::string section = lookupScope(json, "transcription");
        std::string mode = "clipboard";
        // An unrecognised mode falls back to the default rather than refusing to
        // start. Local dictation is the safe reading of a misspelled setting, and
        // the daemon is unusable without one.
        if (readSectionString(section, "output_mode", mode) &&
            (mode == "clipboard" || mode == "stream")) {
            config.transcription.output_mode = mode;
        }

        int value = 0;
        if (readSectionInt(section, "stream_chunk_ms", value) && value >= 200 && value <= 5000) {
            config.transcription.stream_chunk_ms = value;
        }
        if (readSectionInt(section, "stream_commit_ms", value) && value >= 0 && value <= 5000) {
            config.transcription.stream_commit_ms = value;
        }

        // The local engine choice. Anything unrecognised keeps
        // whisper, which is what a misspelled setting should
        // mean rather than an engine that does not exist.
        std::string engine = "whisper";
        if (readSectionString(section, "engine", engine) &&
            (engine == "whisper" || engine == "voz")) {
            config.transcription.engine = engine;
        }
    }

    {
        std::string section = lookupScope(json, "voz");
        readSectionString(section, "helper_path", config.voz.helper_path);
        readSectionString(section, "cache_root", config.voz.cache_root);
        config.voz.cache_root = expandPath(config.voz.cache_root);
    }

    return config;
}

}
