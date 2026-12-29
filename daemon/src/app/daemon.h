#pragma once

#include <string>
#include <memory>
#include <atomic>
#include <chrono>
#include <mutex>
#include <cstdint>

#include "config/config.h"
#include <optional>

namespace saxon {

class IpcServer;
class WhisperEngine;
class ModelManager;
class AudioCapture;
class DictationSession;
class TranscriptionStore;
class CloudTranscriber;
class WhisperBackend;
class VozEngine;
class MicrophoneKeyMonitor;

struct DaemonState {
    DaemonConfig* config = nullptr;
    std::unique_ptr<WhisperEngine> engine;
    std::unique_ptr<ModelManager> model_manager;
    std::unique_ptr<AudioCapture> audio_capture;
    std::unique_ptr<TranscriptionStore> store;
    std::unique_ptr<CloudTranscriber> cloud;
    std::unique_ptr<WhisperBackend> whisper;
    std::unique_ptr<VozEngine> voz;
    // Declared last: quiesce delivery before backends/capture are destroyed.
    std::unique_ptr<DictationSession> session;
};

class Daemon {
public:
    Daemon();
    ~Daemon();

    // `debug_override` turns on the global debug switch regardless of the config
    // file, so the daemon can be run with extra diagnostics without editing it.
    bool initialize(const std::string& config_path = "", bool debug_override = false,
                    bool memory_pressure = false);
    bool start();
    void stop();
    bool isRunning() const { return running_; }
    bool shouldShutdown() const { return should_shutdown_; }

    std::string handleCommand(const std::string& request_json);
    // Called by the daemon loop; emits only capture health transitions.
    void logCaptureDiagnostics();
    // Pump the session event tap on the same main run loop that owns daemon
    // startup and shutdown. IPC workers request tap changes; this loop applies them.
    void runMicrophoneKeyLoopIteration(std::chrono::milliseconds timeout);
    // Called by the main loop with the OS pressure signal. Never unloads during
    // capture, inference, download, or another lifecycle operation.
    void maintainModels(bool memory_pressure = false);

private:
    std::string statusResponse() const;
    std::optional<std::string> handleRecordingCommand(const std::string& command, const std::string& request_json);
    std::optional<std::string> handleModelsCommand(const std::string& command, const std::string& request_json);
    std::optional<std::string> handleAudioCommand(const std::string& command, const std::string& request_json);
    std::optional<std::string> handleOutputCommand(const std::string& command, const std::string& request_json);
    std::optional<std::string> handleCloudCommand(const std::string& command, const std::string& request_json);
    std::optional<std::string> handleHistoryCommand(const std::string& command, const std::string& request_json);
    std::string recordingResponse() const;
    std::string transcribeRecording();
    // Which engine the next recording will use: "cloud" when a provider is
    // ready, otherwise "local" (whisper or Voz, per the engine setting),
    // or "stream" when the local engine delivers as you go.
    std::string activeEngine() const;
    bool isStreamingOutput() const;
    // Whether the local engine choice is Voz, which runs in the
    // helper instead of a whisper model. Requires config_mutex_.
    bool engineIsVozLocked() const;
    bool engineIsVoz() const;
    // The Voz helper and model state, as the status and engine
    // replies carry it.
    std::string vozStatusJson() const;
    // Finish an in-progress stream: the last pass, the history entry, and the
    // response the stop commands share in stream mode.
    std::string finishStreamingResponse();
    // Prepare a model for a recording. Refuses while a stream is running, since
    // both drive the same whisper context.
    bool prepareLocalModel(std::string* error);
    std::string listModelsResponse() const;
    int countInstalledModels() const;
    std::string retentionResponse() const;
    std::string audioDeviceResponse() const;
    std::string cloudConfigResponse() const;
    std::string outputModeResponse() const;
    // The same fields, for a caller already holding config_mutex_.
    std::string outputModeResponseLocked() const;
    // The Accessibility verdict as a JSON object. It carries no key of its own,
    // so a caller sending it to a client has to name it.
    std::string injectionResponseLocked() const;
    std::string setCloudConfig(const std::string& request_json);
    std::string testCloudConfig();
    bool persistSelectedModel(const std::string& name);
    bool persistWarmMode(bool enabled);
    bool warmModeEnabled() const;
    bool automaticMemoryManagementEnabled() const;
    bool loadWarmModel(std::string* error, const std::string& engine = "");
    // Writes only the fields that differ from `previous`, so an unrelated cloud
    // setting is never rewritten. False leaves the daemon on `previous` rather
    // than on a setting the user cannot keep.
    bool persistCloudConfig(const DaemonConfig::CloudConfig& previous,
                            const DaemonConfig::CloudConfig& updated);
    void applyRetentionPolicy();
    std::atomic<bool> running_{false};
    std::atomic<bool> should_shutdown_{false};
    std::atomic<bool> downloading_voz_{false};
    std::atomic<bool> memory_pressure_{false};
    std::mutex model_operation_mutex_;
    std::mutex recording_operation_mutex_;
    mutable std::mutex config_mutex_;
    mutable std::mutex shortcut_event_mutex_;
    std::string shortcut_event_;
    int64_t shortcut_event_ms_ = 0;
    std::mutex capture_log_mutex_;
    uint64_t logged_capture_session_ = 0;
    std::string logged_capture_health_;
    bool logged_first_audio_ = false;
    bool logged_capture_finished_ = false;
    std::unique_ptr<IpcServer> ipc_server_;
    std::unique_ptr<MicrophoneKeyMonitor> microphone_key_monitor_;
    DaemonState state_;
};

}
