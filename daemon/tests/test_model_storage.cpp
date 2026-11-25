#include "ipc/json_fields.h"
#include "config/config.h"
#include "app/daemon.h"
#include "storage/transcription_store.h"
#include "backends/whisper/whisper_engine.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <unistd.h>

using saxon::Config;
using saxon::Daemon;
using saxon::ModelConfig;
using saxon::WhisperConfig;
using saxon::WhisperEngine;
using saxon::TranscriptionResult;

namespace saxon {
// Model management is filesystem work; the engine only has to accept a load.
WhisperEngine::WhisperEngine() = default;
WhisperEngine::~WhisperEngine() = default;
bool WhisperEngine::loadModel(const std::string& path, int) {
    model_path_ = path;
    loaded_ = true;
    return true;
}
bool WhisperEngine::unloadModel() { loaded_ = false; return true; }
bool WhisperEngine::isLoaded() const { return loaded_; }
TranscriptionResult WhisperEngine::transcribe(const int16_t*, size_t, int,
                                              const std::string&, float, int) {
    return {};
}

// Streaming is not exercised here; the daemon is left on its one-shot path.
bool WhisperEngine::startStreaming(int, const std::string&, float, int) { return false; }
bool WhisperEngine::isStreaming() const { return false; }
void WhisperEngine::stopStreaming() {}
std::vector<StreamSegment> WhisperEngine::pumpStreaming(const int16_t*, size_t, bool) { return {}; }
size_t WhisperEngine::tailPaddingSamples(int) { return 0; }
}

namespace {

bool has(const std::string& value, const std::string& field) {
    return value.find(field) != std::string::npos;
}

// Anchoring on the key *and* its colon matters: {"mode":"count","count":5}
// contains "count" twice, and only the second is the key.
long long numberAfter(const std::string& json, const std::string& key) {
    const std::string quoted = "\"" + key + "\"";
    size_t pos = json.find(quoted);
    assert(pos != std::string::npos);
    while (json.find_first_not_of(" \t\n", pos + quoted.size()) != pos + quoted.size() ||
           json[json.find_first_not_of(" \t\n", pos + quoted.size())] != ':') {
        pos = json.find(quoted, pos + 1);
        assert(pos != std::string::npos);
    }
    size_t colon = json.find_first_not_of(" \t\n", pos + quoted.size());
    size_t start = json.find_first_not_of(" \t\n", colon + 1);
    assert(start != std::string::npos);
    return std::stoll(json.substr(start));
}

// Each model reports its own size_bytes, so directory totals are read from the
// trailing storage object rather than from the first match in the document.
long long objectNumber(const std::string& json, const std::string& object, const std::string& key) {
    size_t start = json.find("\"" + object + "\":");
    assert(start != std::string::npos);
    return numberAfter(json.substr(start), key);
}

long long storageNumber(const std::string& json, const std::string& key) {
    return objectNumber(json, "storage", key);
}

long long retentionNumber(const std::string& json, const std::string& key) {
    return objectNumber(json, "retention", key);
}

void writeFile(const std::filesystem::path& path, size_t bytes) {
    std::ofstream file(path, std::ios::binary);
    file << std::string(bytes, 'x');
}

struct Fixture {
    std::filesystem::path directory;
    std::filesystem::path models;
    std::filesystem::path config;
    Daemon daemon;
    // A second connection to the same database lets the test seed history
    // without adding a command that only exists for testing.
    std::unique_ptr<saxon::TranscriptionStore> seed;

    explicit Fixture(const std::string& extra_config = "") {
        char pattern[] = "/tmp/saxon-storage-test-XXXXXX";
        char* created = mkdtemp(pattern);
        assert(created);
        directory = created;
        models = directory / "models";
        config = directory / "config.json";
        std::filesystem::create_directories(models);
        std::ofstream file(config);
        file << "{\"model_dir\":\"" << models.string() << "\","
             << "\"database_path\":\"" << (directory / "history.db").string() << "\"";
        if (!extra_config.empty()) file << "," << extra_config;
        file << "}";
        file.close();
    }

    ~Fixture() { daemon.stop(); std::filesystem::remove_all(directory); }

    bool start() { return daemon.initialize(config.string()); }

    std::string call(const std::string& command) {
        return daemon.handleCommand("{\"command\":\"" + command + "\"}");
    }

    std::string withParam(const std::string& command, const std::string& name, const std::string& value) {
        return daemon.handleCommand("{\"command\":\"" + command + "\",\"params\":{\"" + name + "\":" + value + "}}");
    }

    std::string readConfig() const {
        std::ifstream file(config);
        return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }

    int64_t addEntry(const std::string& text) {
        if (!seed) {
            seed = std::make_unique<saxon::TranscriptionStore>((directory / "history.db").string());
            assert(seed->initialize());
        }
        saxon::TranscriptionEntry entry;
        entry.text = text;
        entry.model = "tiny";
        return seed->saveTranscription(entry);
    }
};

void test_list_models_reports_storage() {
    Fixture f;
    writeFile(f.models / "ggml-tiny.bin", 4096);
    writeFile(f.models / "ggml-small.bin", 8192);
    assert(f.start());

    std::string response = f.call("list_models");
    assert(has(response, "\"ok\":true"));
    assert(has(response, "\"size_bytes\":4096"));
    assert(has(response, "\"size_bytes\":8192"));
    // A model that was never downloaded reports no size and no availability.
    assert(has(response, "\"description\":\"Best accuracy, slower\""));

    assert(storageNumber(response, "models_installed") == 2);
    assert(storageNumber(response, "models_total") == 4);
    assert(storageNumber(response, "size_bytes") == 12288);
    assert(storageNumber(response, "max_models_on_disk") == 2);
    assert(storageNumber(response, "free_bytes") > 0);
    assert(has(response, "\"over_limit\":false"));
    assert(has(response, "\"model_dir\":\"" + f.models.string() + "\""));
}

void test_max_models_persists_and_is_enforced() {
    Fixture f("\"max_models_on_disk\":3");
    writeFile(f.models / "ggml-tiny.bin", 16);
    writeFile(f.models / "ggml-small.bin", 16);
    writeFile(f.models / "ggml-medium.bin", 16);
    assert(f.start());
    assert(storageNumber(f.call("list_models"), "max_models_on_disk") == 3);

    // The limit cannot drop below what is already on disk.
    assert(has(f.withParam("set_max_models", "max", "2"), "max_models_below_installed"));
    assert(storageNumber(f.call("list_models"), "max_models_on_disk") == 3);

    assert(has(f.withParam("set_max_models", "max", "0"), "invalid_params"));
    assert(has(f.withParam("set_max_models", "max", "17"), "invalid_params"));

    assert(has(f.withParam("set_max_models", "max", "5"), "\"ok\":true"));
    assert(storageNumber(f.call("list_models"), "max_models_on_disk") == 5);
    assert(has(f.readConfig(), "\"max_models_on_disk\""));
    // Every other setting in the document survives the rewrite.
    assert(has(f.readConfig(), "\"model_dir\""));
    assert(has(f.readConfig(), "\"database_path\""));

    // The value a fresh daemon reads back is the one that was saved.
    saxon::DaemonConfig reloaded = Config::load(f.config.string());
    assert(reloaded.model_management.max_models_on_disk == 5);
}

void test_max_models_reports_over_limit() {
    Fixture f("\"max_models_on_disk\":1");
    writeFile(f.models / "ggml-tiny.bin", 16);
    writeFile(f.models / "ggml-small.bin", 16);
    assert(f.start());
    assert(has(f.call("list_models"), "\"over_limit\":true"));
}

void test_delete_model() {
    Fixture f;
    std::filesystem::path tiny = f.models / "ggml-tiny.bin";
    writeFile(tiny, 32);
    assert(f.start());

    assert(has(f.withParam("delete_model", "name", "\"Nope\""), "model_not_found"));
    assert(has(f.withParam("delete_model", "name", ""), "invalid_params"));
    assert(std::filesystem::exists(tiny));

    assert(has(f.withParam("delete_model", "name", "\"tiny\""), "\"ok\":true"));
    assert(!std::filesystem::exists(tiny));
    assert(storageNumber(f.call("list_models"), "models_installed") == 0);

    // Deleting a model that is not on disk reports it rather than failing silently.
    assert(has(f.withParam("delete_model", "name", "\"tiny\""), "model_not_found"));
}

void test_delete_model_refuses_loaded_model() {
    Fixture f;
    writeFile(f.models / "ggml-tiny.bin", 32);
    assert(f.start());

    assert(has(f.withParam("load_model", "name", "\"tiny\""), "\"ok\":true"));
    assert(has(f.withParam("delete_model", "name", "\"tiny\""), "model_in_use"));
    assert(std::filesystem::exists(f.models / "ggml-tiny.bin"));

    assert(has(f.call("unload_model"), "\"ok\":true"));
    assert(has(f.withParam("delete_model", "name", "\"tiny\""), "\"ok\":true"));
}

void test_delete_model_unlinks_symlink_only() {
    Fixture f;
    // A model linked from a shared whisper.cpp checkout, as install.sh creates.
    std::filesystem::path external = f.directory / "shared-ggml-small.bin";
    writeFile(external, 64);
    std::filesystem::create_symlink(external, f.models / "ggml-small.bin");
    assert(f.start());

    assert(storageNumber(f.call("list_models"), "size_bytes") == 64);
    assert(has(f.withParam("delete_model", "name", "\"Whisper Small\""), "\"ok\":true"));
    assert(!std::filesystem::exists(f.models / "ggml-small.bin"));
    // Only the link is removed; the file it pointed at is untouched.
    assert(std::filesystem::exists(external));
}

void test_load_model_reports_missing_file() {
    Fixture f;
    assert(f.start());

    // An unknown name and a name whose file is absent are different problems,
    // and the message has to name the path that was tried.
    assert(has(f.withParam("load_model", "name", "\"Nope\""), "model_not_found"));

    std::string missing = f.withParam("load_model", "name", "\"tiny\"");
    assert(has(missing, "model_file_missing"));
    assert(has(missing, "ggml-tiny.bin"));
    // A refused load leaves the model manager idle rather than half-changed.
    assert(has(f.call("status"), "\"model_state\":\"unloaded\""));
}

void test_load_model_accepts_a_present_file() {
    Fixture f;
    writeFile(f.models / "ggml-tiny.bin", 32);
    assert(f.start());
    assert(has(f.withParam("load_model", "name", "\"tiny\""), "\"ok\":true"));
    assert(has(f.call("status"), "\"model_state\":\"loaded\""));
}

void test_list_history_reports_total_and_retention() {
    Fixture f;
    assert(f.start());

    for (int i = 0; i < 3; ++i) {
        assert(f.addEntry("Entry " + std::to_string(i)) > 0);
    }

    std::string response = f.call("list_history");
    assert(has(response, "\"ok\":true"));
    assert(has(response, "\"total\":3"));
    assert(retentionNumber(response, "stored") == 3);
    // Retention defaults to a 30-day window with audio off.
    assert(has(response, "\"mode\":\"days\""));
    assert(retentionNumber(response, "days") == 30);
    assert(has(response, "\"retain_audio\":false"));
    assert(retentionNumber(response, "with_audio") == 0);

    // A page is still a page: the total describes the whole history.
    std::string page = f.daemon.handleCommand("{\"command\":\"list_history\",\"params\":{\"limit\":2,\"offset\":0}}");
    assert(has(page, "\"total\":3"));
}

void test_set_retention_validates_and_persists() {
    Fixture f("\"retention_mode\":\"count\",\"retention_count\":2,\"retain_audio\":true");
    assert(f.start());

    std::string current = f.call("get_retention");
    assert(has(current, "\"mode\":\"count\""));
    assert(retentionNumber(current, "count") == 2);
    assert(has(current, "\"retain_audio\":true"));

    assert(has(f.withParam("set_retention", "mode", "\"weekly\""), "invalid_params"));
    assert(has(f.withParam("set_retention", "days", "-1"), "invalid_params"));
    assert(has(f.withParam("set_retention", "count", "999999999"), "invalid_params"));
    assert(has(f.withParam("set_retention", "count", "1.5"), "invalid_params"));
    assert(has(f.daemon.handleCommand("{\"command\":\"set_retention\"}"), "invalid_params"));

    // A refused change must leave the policy as it was.
    assert(retentionNumber(f.call("get_retention"), "count") == 2);

    assert(has(f.withParam("set_retention", "count", "5"), "\"ok\":true"));
    assert(retentionNumber(f.call("get_retention"), "count") == 5);

    std::string config = f.readConfig();
    assert(has(config, "\"retention_count\""));
    assert(has(config, "\"retention_mode\":\"count\""));
    // Rewriting a string and a number in the same document keeps both valid.
    saxon::DaemonConfig reloaded = saxon::Config::load(f.config.string());
    assert(reloaded.history.retention_count == 5);
    assert(reloaded.history.retention_mode == "count");
}

void test_count_retention_prunes_oldest_with_audio() {
    Fixture f("\"retention_mode\":\"count\",\"retention_count\":3,\"retain_audio\":true");
    assert(f.start());

    std::vector<int16_t> tone(1600, 1000);
    for (int i = 0; i < 5; ++i) {
        int64_t id = f.addEntry("Entry " + std::to_string(i));
        assert(id > 0);
        assert(f.seed->saveAudio(id, tone, 16000));
    }
    assert(f.call("get_retention").find("\"with_audio\":5") != std::string::npos);

    // Lowering the limit keeps the newest rows and their audio files.
    assert(has(f.withParam("set_retention", "count", "2"), "\"ok\":true"));
    std::string after = f.call("get_retention");
    assert(retentionNumber(after, "stored") == 2);
    assert(retentionNumber(after, "with_audio") == 2);

    auto kept = f.seed->listHistory(10);
    assert(kept.size() == 2);
    assert(kept[0].text == "Entry 4" && kept[1].text == "Entry 3");
    for (const auto& entry : kept) {
        assert(!entry.audio_path.empty());
        assert(std::filesystem::exists(entry.audio_path));
    }
}

void test_delete_model_with_trailing_separator_in_model_dir() {
    // model_dir is configured by hand, so a trailing separator has to keep
    // working: it must not be mistaken for a path outside the directory.
    Fixture f;
    writeFile(f.models / "ggml-tiny.bin", 32);
    std::ofstream config(f.config);
    config << "{\"model_dir\":\"" << f.models.string() << "/\","
           << "\"database_path\":\"" << (f.directory / "history.db").string() << "\"}";
    config.close();
    assert(f.start());

    assert(has(f.withParam("delete_model", "name", "\"tiny\""), "\"ok\":true"));
    assert(!std::filesystem::exists(f.models / "ggml-tiny.bin"));
}

void test_update_int_setting_shapes() {
    char pattern[] = "/tmp/saxon-config-test-XXXXXX";
    char* created = mkdtemp(pattern);
    assert(created);
    std::filesystem::path directory(created);
    std::filesystem::path file = directory / "config.json";

    auto write = [&file](const std::string& contents) {
        std::ofstream out(file, std::ios::trunc);
        out << contents;
    };
    auto read = [&file] {
        std::ifstream in(file);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };

    // Replace in place.
    write("{\"model_management\": {\"warm_mode\": false, \"max_models_on_disk\": 2}}");
    assert(Config::updateIntSetting(file.string(), "model_management", "max_models_on_disk", 4));
    assert(read() == "{\"model_management\": {\"warm_mode\": false, \"max_models_on_disk\": 4}}");

    // Add to an existing section that does not have the key yet.
    write("{\"model_management\": {\"warm_mode\": false}, \"history\": {}}");
    assert(Config::updateIntSetting(file.string(), "model_management", "max_models_on_disk", 3));
    assert(has(read(), "\"max_models_on_disk\": 3"));
    assert(has(read(), "\"warm_mode\": false"));
    assert(has(read(), "\"history\": {}"));
    assert(saxon::Config::load(file.string()).model_management.max_models_on_disk == 3);

    // Add a missing section.
    write("{\"history\": {}}");
    assert(Config::updateIntSetting(file.string(), "model_management", "max_models_on_disk", 2));
    assert(has(read(), "\"model_management\""));
    assert(has(read(), "\"history\""));

    // A missing file is reported instead of silently doing nothing.
    assert(!Config::updateIntSetting((directory / "absent.json").string(), "model_management", "max_models_on_disk", 2));
    // So is a document that is not a JSON object.
    write("not json at all");
    assert(!Config::updateIntSetting(file.string(), "model_management", "max_models_on_disk", 2));

    // A non-positive or malformed limit keeps the default rather than the file's value.
    write("{\"max_models_on_disk\": 0}");
    assert(saxon::Config::load(file.string()).model_management.max_models_on_disk == 2);
    write("{\"max_models_on_disk\": \"many\"}");
    assert(saxon::Config::load(file.string()).model_management.max_models_on_disk == 2);
    write("{\"max_models_on_disk\": 5}");
    assert(saxon::Config::load(file.string()).model_management.max_models_on_disk == 5);

    std::filesystem::remove_all(directory);
}

void test_model_path_resolution() {
    WhisperConfig config;
    config.model_dir = "/models";
    assert(saxon::resolveModelPath(config, {"a", "ggml-a.bin", ""}) == "/models/ggml-a.bin");
    assert(saxon::resolveModelPath(config, {"b", "/elsewhere/ggml-b.bin", ""}) == "/elsewhere/ggml-b.bin");
    assert(saxon::resolveModelPath(config, {"c", "", ""}).empty());
}

} // namespace

void test_json_lookup_ignores_matching_values() {
    // {"mode":"count", ...} contains "count" as a value; reading the key must
    // not return that value or anything after it.
    std::string json = "{\"mode\":\"count\",\"days\":30,\"count\":5}";
    assert(saxon::getJsonValue(json, "count") == "5");
    assert(saxon::getJsonValue(json, "mode") == "count");
    assert(saxon::getJsonValue(json, "days") == "30");
    assert(saxon::getJsonValue(json, "missing").empty());
}

int main(int argc, char** argv) {
    // Feed actual daemon responses through the Swift decoder in test-app.sh.
    if (argc == 3 && std::string(argv[1]) == "--export-ipc-fixtures") {
        Fixture f;
        writeFile(f.models / "ggml-tiny.bin", 4096);
        assert(f.start());
        std::ofstream out(argv[2]);
        assert(out);
        for (const auto& command : {"status", "list_models", "get_output_mode",
                                    "get_input_injection", "get_engine", "voz_status"}) {
            out << f.call(command);
        }
        out << f.withParam("set_engine", "engine", "\"voz\"");
        out << f.withParam("set_engine", "engine", "\"voz\"");
        out << f.call("status");
        out << f.withParam("set_engine", "engine", "\"whisper\"");
        return 0;
    }
    test_list_models_reports_storage();
    test_max_models_persists_and_is_enforced();
    test_max_models_reports_over_limit();
    test_load_model_reports_missing_file();
    test_load_model_accepts_a_present_file();
    test_delete_model();
    test_delete_model_refuses_loaded_model();
    test_delete_model_unlinks_symlink_only();
    test_list_history_reports_total_and_retention();
    test_set_retention_validates_and_persists();
    test_count_retention_prunes_oldest_with_audio();
    test_delete_model_with_trailing_separator_in_model_dir();
    test_update_int_setting_shapes();
    test_model_path_resolution();
    test_json_lookup_ignores_matching_values();
    std::cout << "Model storage tests passed\n";
}
