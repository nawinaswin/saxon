#include "audio/audio_capture.h"

#include <cassert>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

using namespace saxon;
using namespace std::chrono_literals;

namespace {
volatile sig_atomic_t stop_fixture = 0;
void stopHandler(int) { stop_fixture = 1; }

void writeBytes(int fd, const std::vector<uint8_t>& bytes) {
    size_t offset = 0;
    while (offset < bytes.size()) {
        ssize_t written = write(fd, bytes.data() + offset, bytes.size() - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) _exit(91);
        offset += static_cast<size_t>(written);
    }
}

int runFixture(const std::string& mode) {
    if (mode == "fake:denied") {
        const std::string error = "Microphone access denied by test device\n";
        writeBytes(STDERR_FILENO, {error.begin(), error.end()});
        return 7;
    }
    if (mode == "fake:late-failure") {
        writeBytes(STDOUT_FILENO, {0x34, 0x12});
        std::this_thread::sleep_for(300ms);
        const std::string error = "Test microphone disconnected\n";
        writeBytes(STDERR_FILENO, {error.begin(), error.end()});
        return 9;
    }
    if (mode == "fake:ignore-stop") {
        signal(SIGTERM, SIG_IGN);
        while (true) pause();
    }
    signal(SIGTERM, stopHandler);
    if (mode == "fake:delayed-silence") {
        std::this_thread::sleep_for(350ms);
        writeBytes(STDOUT_FILENO, {0, 0});
        while (!stop_fixture) usleep(1000);
        return 0;
    }
    if (mode == "fake:permission-pending") {
        while (!stop_fixture) usleep(1000);
        return 0;
    }
    if (mode != "fake:stream device ; apostrophe' $") return 93;
    // Fill more than a pipe's capacity to exercise concurrent stderr draining.
    writeBytes(STDERR_FILENO, std::vector<uint8_t>(100000, 'x'));
    writeBytes(STDOUT_FILENO, {0x34});
    std::this_thread::sleep_for(30ms);
    writeBytes(STDOUT_FILENO, {0x12, 0xcd});
    std::this_thread::sleep_for(30ms);
    writeBytes(STDOUT_FILENO, {0xab});
    while (!stop_fixture) usleep(1000);
    // A graceful stop must drain these final samples before returning.
    writeBytes(STDOUT_FILENO, {0xfe, 0xff});
    return 0;
}

template <typename Predicate>
bool eventually(Predicate predicate) {
    auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

void assertNoChildren() {
    // Darwin can briefly report a child during cleanup of a failed posix_spawn.
    assert(eventually([] {
        int status;
        errno = 0;
        pid_t result = waitpid(-1, &status, WNOHANG);
        assert(result <= 0); // A returned PID would be an unreaped zombie.
        return result == -1 && errno == ECHILD;
    }));
}

} // namespace

int main(int argc, char** argv) {
    for (int index = 1; index + 1 < argc; ++index) {
        if (std::string(argv[index]) == "-i") return runFixture(argv[index + 1]);
    }
    char directory_template[] = "/tmp/saxon-audio-test-XXXXXX";
    char* directory = mkdtemp(directory_template);
    assert(directory);
    std::filesystem::path fixture = std::filesystem::path(directory) / "fake ffmpeg";
    std::filesystem::create_symlink(std::filesystem::absolute(argv[0]), fixture);
    AudioCaptureConfig config;
    config.ffmpeg_path = fixture.string();
    // These cases drive a stand-in for FFmpeg, so they exercise the fallback
    // backend rather than the Core Audio one.
    config.backend = "ffmpeg";

    {
        auto missing_config = config;
        missing_config.ffmpeg_path += " missing";
        AudioCapture capture(missing_config);
        assert(!capture.startCapture());
        assert(!capture.isCapturing());
        assert(capture.getLastError().find("Failed to start FFmpeg") != std::string::npos);
        assert(capture.diagnostics().health == "failed");
        assert(!capture.diagnostics().backend_start_ms);
        assert(!capture.diagnostics().first_audio_ms);
        capture.stopCapture();
        assertNoChildren();
    }
    {
        config.input_device = "fake:denied";
        AudioCapture capture(config);
        assert(!capture.startCapture());
        assert(!capture.isCapturing());
        assert(capture.getLastError().find("Microphone access denied") != std::string::npos);
        capture.stopCapture();
        assertNoChildren();
    }
    {
        config.input_device = "fake:stream device ; apostrophe' $";
        AudioCapture capture(config);
        for (int run = 0; run < 2; ++run) {
            assert(capture.startCapture());
            const auto session_id = capture.diagnostics().session_id;
            assert(capture.startCapture());
            assert(capture.diagnostics().session_id == session_id);
            assert(eventually([&] { return capture.getCapturedAudio().size() == 2; }));
            assert(capture.getLastError().empty());
            capture.stopCapture();
            assert(!capture.isCapturing());
            assert(capture.getLastError().empty());
            assert((capture.getCapturedAudio() ==
                    std::vector<int16_t>{0x1234, static_cast<int16_t>(0xabcd), -2}));
            const auto report = capture.diagnostics();
            assert(report.health == "stopped" && !report.backend_running);
            assert(report.backend == "ffmpeg" && report.received_samples == 3);
            assert(report.backend_start_ms && report.first_audio_ms);
            assert(*report.first_audio_ms <= report.elapsed_ms);
            assertNoChildren();
        }
        capture.clearCapturedAudio();
        assert(capture.getCapturedAudio().empty());
        capture.stopCapture();
    }
    {
        config.input_device = "fake:delayed-silence";
        AudioCapture capture(config);
        assert(capture.startCapture());
        assert(eventually([&] { return capture.diagnostics().first_audio_ms.has_value(); }));
        const auto report = capture.diagnostics();
        assert(report.health == "streaming" && report.received_samples == 1);
        assert(*report.first_audio_ms >= 300);
        // Zero-valued audio is still arriving audio; amplitude is never tested.
        assert(capture.getCapturedAudio() == std::vector<int16_t>{0});
        capture.stopCapture();
        capture.clearCapturedAudio();
        assert(capture.diagnostics().received_samples == 1);
        assert(capture.diagnostics().first_audio_ms == report.first_audio_ms);
        assertNoChildren();
    }
    {
        config.input_device = "fake:late-failure";
        AudioCapture capture(config);
        for (int run = 0; run < 2; ++run) {
            assert(capture.startCapture());
            assert(eventually([&] { return !capture.isCapturing(); }));
            assert(capture.getLastError().find("Test microphone disconnected") != std::string::npos);
            assert(capture.getCapturedAudio() == std::vector<int16_t>{0x1234});
            // Restart must reap/join a previous failed capture without needing stop.
            assertNoChildren();
        }
        capture.stopCapture();
    }
    {
        config.input_device = "fake:permission-pending";
        AudioCapture capture(config);
        auto started = std::chrono::steady_clock::now();
        assert(capture.startCapture());
        assert(std::chrono::steady_clock::now() - started < 1s);
        assert(capture.isCapturing());
        assert(capture.getCapturedAudio().empty());
        assert(capture.diagnostics().health == "waiting_for_audio");
        assert(!capture.diagnostics().first_audio_ms);
        assert(capture.getLastError().empty());
        capture.stopCapture();
        assertNoChildren();
    }
    {
        config.input_device = "fake:ignore-stop";
        AudioCapture capture(config);
        assert(capture.startCapture());
        auto started = std::chrono::steady_clock::now();
        capture.stopCapture();
        assert(std::chrono::steady_clock::now() - started < 2500ms);
        assert(!capture.isCapturing());
        assertNoChildren();
    }
    std::filesystem::remove_all(directory);
    std::cout << "Audio capture lifecycle tests passed\n";
    return 0;
}
