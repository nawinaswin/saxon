#pragma once

#include <string>
#include <memory>
#include <atomic>
#include <mutex>

namespace saxon {

// Read one value out of a flat JSON request. A key is matched only where it is
// followed by a colon, so a string value that happens to equal the key is never
// mistaken for the field.
std::string getJsonValue(const std::string& json, const std::string& key);
int getJsonInt(const std::string& json, const std::string& key, int default_val = 0);
bool getJsonBool(const std::string& json, const std::string& key, bool default_val = false);
bool hasJsonKey(const std::string& json, const std::string& key);

class IpcServer;
struct DaemonConfig;
class WhisperEngine;
class ModelManager;
class AudioCapture;
class RecordingSession;
class TranscriptionStore;

struct DaemonState {
    DaemonConfig* config = nullptr;
    std::unique_ptr<WhisperEngine> engine;
    std::unique_ptr<ModelManager> model_manager;
    std::unique_ptr<AudioCapture> audio_capture;
    std::unique_ptr<RecordingSession> recording_session;
    std::unique_ptr<TranscriptionStore> store;
};

class Daemon {
public:
    Daemon();
    ~Daemon();

    bool initialize(const std::string& config_path = "");
    bool start();
    void stop();
    bool isRunning() const { return running_; }
    bool shouldShutdown() const { return should_shutdown_; }

    std::string handleCommand(const std::string& request_json);

private:
    std::string recordingResponse() const;
    std::string transcribeRecording();
    std::string listModelsResponse() const;
    int countInstalledModels() const;
    std::string retentionResponse() const;
    std::string audioDeviceResponse() const;
    bool persistSelectedModel(const std::string& name);
    void applyRetentionPolicy();
    std::atomic<bool> running_{false};
    std::atomic<bool> should_shutdown_{false};
    std::mutex model_operation_mutex_;
    mutable std::mutex config_mutex_;
    std::unique_ptr<IpcServer> ipc_server_;
    DaemonState state_;
};

}
