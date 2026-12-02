#include "app/daemon.h"
#include "app/command_support.h"
#include "audio/audio_capture.h"
#include "audio/audio_file.h"
#include "backends/whisper/whisper_backend.h"
#include "backends/cloud/cloud_transcriber.h"
#include "backends/voz/voz_engine.h"
#include "session/dictation_session.h"
#include "output/text_injector.h"
#include <algorithm>
#include <charconv>
#include <cctype>
#include <iostream>

namespace saxon {

namespace {

bool hasTranscribedText(const std::string& text) {
    return std::any_of(text.begin(), text.end(), [](unsigned char character) {
        return !std::isspace(character);
    });
}

} // namespace

std::string Daemon::recordingResponse() const {
    auto recording = state_.session->status();
    return okResponse("\"recording\":" + std::string(recording.recording ? "true" : "false") +
        ",\"pending_recording\":" + std::string(recording.pending ? "true" : "false") +
        ",\"recorded_samples\":" + std::to_string(recording.sample_count) +
        ",\"capture_diagnostics\":" + captureDiagnosticsJson(state_.audio_capture->diagnostics()));
}

bool Daemon::prepareLocalModel(std::string* error) {
    if (state_.model_manager->isModelLoaded()) return true;

    std::string selected = state_.model_manager->getSelectedModelName();
    if (selected.empty()) {
        *error = "Choose a model, then record again";
        return false;
    }
    try {
        if (!state_.model_manager->loadModel(selected)) {
            *error = "Loading " + selected + " failed; load it manually, then record again";
            return false;
        }
    } catch (const std::exception& failure) {
        *error = "Loading " + selected + " failed: " + failure.what();
        return false;
    }
    return true;
}

std::string Daemon::finishStreamingResponse() {
    // The capture buffer has already been emptied into the pending recording by
    // this point, so the final pass is handed that instead.
    std::shared_ptr<const std::vector<int16_t>> audio;
    if (state_.session->status().pending) {
        audio = state_.session->beginTranscription();
    }

    if (audio) state_.session->finishStreaming(*audio);
    else state_.session->cancelStreaming();
    const std::string text = state_.session->typedText();
    const std::string injection_error = state_.session->lastError();
    const bool has_text = hasTranscribedText(text);
    if (audio) state_.session->finishTranscription(injection_error.empty() && has_text);
    // Model changes must remain blocked through the final decode and teardown.
    if (!engineIsVoz()) state_.model_manager->onInferenceEnd();

    const int sample_rate = state_.config->audio.sample_rate > 0
        ? state_.config->audio.sample_rate
        : 16000;
    int64_t duration_ms = audio
        ? static_cast<int64_t>(audio->size()) * 1000 / sample_rate
        : 0;

    if (!text.empty()) {
        TranscriptionEntry entry;
        entry.duration_ms = duration_ms;
        entry.model = engineIsVoz() ? "Voz"
                                    : state_.model_manager->getCurrentModelName();
        entry.text = text;
        entry.metadata = "{\"output_mode\":\"stream\"}";
        int64_t entry_id = state_.store->saveTranscription(entry);
        if (entry_id > 0 && state_.config->history.retain_audio && audio) {
            state_.store->saveAudio(entry_id, *audio, sample_rate);
        }
        applyRetentionPolicy();
    }

    if (!injection_error.empty()) {
        return "{\"ok\":false,\"error\":\"streaming_failed\",\"message\":\"" +
            jsonEscape(injection_error + ". Recording kept for recovery; some text may already have been typed.") +
            "\",\"transcription\":\"" + jsonEscape(text) +
            "\",\"delivery\":\"partial\",\"recording\":false,\"pending_recording\":" +
            std::string(state_.session->status().pending ? "true" : "false") + "}\n";
    }
    if (!has_text) {
        return errorResponse("empty_transcription",
            "No speech was recognized. The recording is kept in memory; check the microphone and selected engine, then retry.");
    }
    std::string response = "\"transcription\":\"" + jsonEscape(text) +
        "\",\"text\":\"" + jsonEscape(text) +
        "\",\"duration_ms\":" + std::to_string(duration_ms) +
        ",\"delivery\":\"typed\"";
    response += ",\"recording\":false,\"pending_recording\":false,\"recorded_samples\":0";
    return okResponse(response);
}

std::string Daemon::transcribeRecording() {
    auto recording = state_.session->status();
    if (recording.recording) return errorResponse("recording_in_progress", "Stop microphone capture before transcribing");
    // Capture may already be closed while the streaming worker/final pass still
    // owns the decoder. A second client must not start one-shot inference then.
    if (state_.session->isStreaming())
        return errorResponse("model_busy", "Streaming is still finishing this recording");
    if (!recording.pending) return errorResponse("no_pending_recording", "No recording is waiting for transcription");

    std::unique_lock<std::mutex> operation(model_operation_mutex_, std::try_to_lock);
    if (!operation.owns_lock()) {
        return errorResponse("model_busy", "Model is busy; your recording is kept in memory. Retry transcription when ready");
    }

    // A ready cloud provider replaces the local engine outright, so a recording
    // can be transcribed with no local model selected or resident at all.
    const bool use_cloud = state_.cloud->isConfigured();
    // Voz runs in the helper on the Neural Engine, so it needs no
    // local model selected or resident either.
    const bool use_voz = !use_cloud && engineIsVoz();

    if (!use_cloud && !use_voz && !state_.model_manager->isModelLoaded()) {
        // A selected model that is not resident is the normal state when warm
        // mode is off, so transcription loads it here instead of failing. The
        // recording stays in memory either way if this cannot be done.
        std::string selected = state_.model_manager->getSelectedModelName();
        if (selected.empty()) {
            return errorResponse("model_not_loaded", "Recording stopped and kept in memory. Choose a model, then transcribe the recording");
        }
        try {
            if (!state_.model_manager->loadModel(selected)) {
                return errorResponse("model_not_loaded",
                    "Recording stopped and kept in memory. Loading " + selected + " failed; load it manually, then transcribe");
            }
        } catch (const std::exception& error) {
            return errorResponse("model_not_loaded",
                "Recording stopped and kept in memory. Loading " + selected + " failed: " + error.what());
        }
    }
    auto audio = state_.session->beginTranscription();
    if (!audio) return errorResponse("no_pending_recording", "No recording is available for transcription");

    const int sample_rate = state_.config->audio.sample_rate > 0
        ? state_.config->audio.sample_rate
        : 16000;

    TranscriptionResult result;
    // Recorded so a history row says which engine produced it, not just which
    // local model happened to be resident.
    std::string model_label;
    std::string language;

    TranscriptionBackend* backend;
    std::string failure_label;
    if (use_cloud) {
        CloudConfig settings = state_.cloud->config();
        int seconds = static_cast<int>(audio->size() / static_cast<size_t>(sample_rate));
        model_label = cloudProviderLabel(settings.provider) + " " +
                      cloudModelForDuration(settings, seconds);
        backend = state_.cloud.get();
        failure_label = "Cloud transcription failed; your recording is kept in memory";
    } else if (use_voz) {
        model_label = "Voz";
        backend = state_.voz.get();
        failure_label = "Voz transcription failed; your recording is kept in memory";
    } else {
        model_label = state_.model_manager->getCurrentModelName();
        backend = state_.whisper.get();
        failure_label = "Transcription failed; your recording is kept in memory";
        state_.model_manager->onInferenceStart();
    }
    TranscriptionOptions options;
    options.sample_rate = sample_rate;
    options.language = state_.config->whisper.language;
    options.temperature = state_.config->whisper.temperature;
    options.max_tokens = state_.config->whisper.max_tokens;
    try {
        result = backend->transcribe(*audio, options);
    } catch (const std::exception& error) {
        result.error_message = error.what();
    } catch (...) {
        result.error_message = failure_label;
    }
    if (!use_cloud && !use_voz) {
        state_.model_manager->onInferenceEnd();
        language = result.language;
    }

    if (!result.success) {
        state_.session->finishTranscription(false);
        return errorResponse("transcription_failed",
            result.error_message.empty() ? failure_label : result.error_message);
    }
    if (!hasTranscribedText(result.text)) {
        state_.session->finishTranscription(false);
        return errorResponse("empty_transcription",
            "No speech was recognized by " + model_label + ". The recording is kept in memory; check the microphone and selected engine, then retry.");
    }

    TranscriptionEntry entry;
    entry.duration_ms = static_cast<int64_t>(result.duration_ms);
    entry.model = model_label;
    entry.language = language;
    entry.text = result.text;
    entry.metadata = "{\"inference_ms\":" + std::to_string(static_cast<int>(result.duration_ms)) + "}";
    int64_t entry_id = state_.store->saveTranscription(entry);

    // Audio is kept only when asked for; the raw samples are otherwise dropped.
    if (entry_id > 0 && state_.config->history.retain_audio) {
        state_.store->saveAudio(entry_id, *audio, sample_rate);
    }
    // Keep the stored history within the policy the user chose.
    applyRetentionPolicy();

    std::string response = okResponse("\"transcription\":\"" + jsonEscape(result.text) +
        "\",\"text\":\"" + jsonEscape(result.text) +
        "\",\"duration_ms\":" + std::to_string(static_cast<int>(result.duration_ms)) +
        ",\"recording\":false,\"pending_recording\":false,\"recorded_samples\":0");
    state_.session->finishTranscription(true);
    return response;
}

std::optional<std::string> Daemon::handleRecordingCommand(
    const std::string& command, const std::string& request_json) {
    if (command == "start_recording") {
        std::lock_guard<std::mutex> recording_lock(recording_operation_mutex_);
        std::unique_lock<std::mutex> model_lock(model_operation_mutex_, std::defer_lock);
        if (isStreamingOutput() && !model_lock.try_lock())
            return errorResponse("model_busy", "A model operation or transcription is in progress");
        // Stream mode has to refuse before the microphone opens. A recording that
        // cannot be delivered anywhere is worse than one that never started.
        if (isStreamingOutput()) {
            std::string reason;
            if (!TextInjector::isAvailable(&reason)) {
                return errorResponse("input_injection_unavailable", reason);
            }
        }
        if (isStreamingOutput()) {
            if (engineIsVoz()) {
                // Voz has no model to load; the helper is
                // what has to be there, and the typing
                // permission is checked when the session
                // starts.
                if (!state_.voz->availability().helper_present) {
                    return errorResponse("voz_helper_missing",
                        "Recording not started. The Voz helper is not installed");
                }
            } else {
                std::string error;
                if (!prepareLocalModel(&error)) {
                    return errorResponse("model_not_loaded",
                        "Recording not started. Streaming needs a local model: " + error);
                }
            }
        }

        uint64_t key_down_timestamp_ns = 0;
        const std::string timestamp = trimmed(getJsonValue(request_json, "key_down_timestamp_ns"));
        if (!timestamp.empty()) {
            const auto parsed = std::from_chars(timestamp.data(), timestamp.data() + timestamp.size(),
                                                key_down_timestamp_ns);
            if (parsed.ec != std::errc{} || parsed.ptr != timestamp.data() + timestamp.size()) {
                return errorResponse("invalid_params", "key_down_timestamp_ns must be an unsigned integer");
            }
        }
        auto result = state_.session->start(key_down_timestamp_ns);
        logCaptureDiagnostics();
        if (!result.ok) return errorResponse(result.error, result.message);

        if (isStreamingOutput()) {
            std::string error;
            if (!engineIsVoz()) state_.model_manager->onInferenceStart();
            TranscriptionOptions options;
            options.sample_rate = state_.config->audio.sample_rate;
            options.language = state_.config->whisper.language;
            options.temperature = state_.config->whisper.temperature;
            options.max_tokens = state_.config->whisper.max_tokens;
            options.chunk_ms = state_.config->transcription.stream_chunk_ms;
            StreamingBackend& backend = engineIsVoz()
                ? static_cast<StreamingBackend&>(*state_.voz)
                : static_cast<StreamingBackend&>(*state_.whisper);
            const bool started = state_.session->startStreaming(backend, options, &error);
            if (!started) {
                if (!engineIsVoz()) state_.model_manager->onInferenceEnd();
                // Leaving a recording running that can never be delivered would
                // leave the user talking into a void, so it is undone.
                state_.session->stop();
                state_.session->discard();
                return errorResponse("input_injection_unavailable", error);
            }
        }
        return recordingResponse();
    }

    if (command == "stop_capture" || command == "stop_recording") {
        std::lock_guard<std::mutex> recording_lock(recording_operation_mutex_);
        const bool streaming = state_.session->isStreaming();
        auto result = state_.session->stop();
        logCaptureDiagnostics();
        if (!result.ok) {
            if (streaming && !engineIsVoz()) {
                state_.model_manager->onInferenceEnd();
            }
            return errorResponse(result.error, result.message);
        }

        if (streaming) {
            // Both stop commands land here. The text is already in the document,
            // so there is nothing left to keep for a later transcription.
            return finishStreamingResponse();
        }

        // Preserve the existing dictation shortcut while exposing capture and
        // transcription independently to clients that need separate controls.
        return command == "stop_capture" ? recordingResponse() : transcribeRecording();
    }

    if (command == "transcribe_recording") {
        // In stream mode the text was typed as it arrived, so transcribing again
        // would produce a second copy of a sentence that is already written.
        if (isStreamingOutput()) {
            auto recording = state_.session->status();
            if (!recording.pending) {
                return errorResponse("no_pending_recording",
                    "Streaming has already typed this recording as it arrived");
            }
        }
        return transcribeRecording();
    }

    if (command == "discard_recording") {
        auto result = state_.session->discard();
        if (!result.ok) return errorResponse(result.error, result.message);
        return recordingResponse();
    }

    if (command == "transcribe") {
        std::string audio_b64 = getJsonValue(request_json, "audio_base64");
        if (audio_b64.empty()) {
            return errorResponse("invalid_params", "audio_base64 required");
        }
        return errorResponse("not_implemented", "Base64 audio decoding not yet implemented");
    }
    return std::nullopt;
}

}
