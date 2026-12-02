// Standalone: c++ -std=c++17 -o build/test_saxdictationctl scripts/tests/test_saxdictationctl.cpp
// Uses socketpair only; never connects to the daemon or touches the clipboard.
#define main saxdictationctl_main
#include "../saxdictationctl.cpp"
#undef main

#include <sstream>
#include <vector>

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename F> void rejects(F action, const char* message) {
    bool rejected = false;
    try { action(); } catch (const std::runtime_error&) { rejected = true; }
    check(rejected, message);
}

Command command(std::initializer_list<std::string> args) {
    std::vector<std::string> values = {"saxdictationctl"};
    values.insert(values.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& value : values) argv.push_back(value.data());
    return make_command(static_cast<int>(argv.size()), argv.data());
}

int main() {
    try {
        auto fields = JsonReader(R"({ "ok": true, "transcription": "Hello \"world\"!\nC:\\tmp\t\u00e9 \uD83D\uDE00" })").object();
        check(fields.at("ok").boolean, "spaced boolean");
        check(extract_text(fields) == "Hello \"world\"!\nC:\\tmp\té 😀", "escaped transcription decoding");
        check(extract_text(JsonReader(R"({"text":"fallback"})").object()) == "fallback", "text fallback");
        check(extract_text(JsonReader(R"({"nested":{"text":"wrong"},"text":"right"})").object()) == "right", "top-level fields only");
        check(extract_text(JsonReader(R"({"ok":true,"entries":[{"text":"not a transcription"}]})").object()).empty(), "history is not pasted");
        check(already_typed(JsonReader(R"({"ok":true,"delivery":"typed","text":"already delivered"})").object()), "streamed result must not be pasted twice");
        check(!already_typed(JsonReader(R"({"ok":true,"text":"typed"})").object()), "batch result still needs paste");
        check(!JsonReader(R"({"ok":false,"message":"contains \"ok\":true"})").object().at("ok").boolean, "error boolean cannot be spoofed by text");
        JsonReader(R"({"nested":[null,true,false,{},[],0,-12.34e+5]})").object();
        for (const char* malformed : {R"({"ok":true)", R"({"text":"\q"})", R"({"text":"\ud800"})", R"({"text":"\udc00"})", R"({"n":01})", R"({"n":1.})", R"({"ok":true,})", R"({"ok":true}garbage)"}) {
            rejects([&] { JsonReader(malformed).object(); }, "malformed response accepted");
        }
        std::string controls;
        for (int c = 0; c < 32; ++c) controls += static_cast<char>(c);
        controls += "\"\\ / café 😀";
        check(extract_text(JsonReader("{\"text\":" + json_string(controls) + "}").object()) == controls, "request string round trip");

        const std::vector<std::pair<std::string, std::string>> commands = {
            {"status", "status"}, {"start", "start_recording"}, {"stop", "stop_recording"},
            {"permissions", "get_input_injection"},
            {"start-recording", "start_recording"}, {"stop-recording", "stop_recording"},
            {"stop-capture", "stop_capture"}, {"transcribe-recording", "transcribe_recording"},
            {"discard-recording", "discard_recording"},
            {"unload-model", "unload_model"}, {"list-models", "list_models"}, {"shutdown", "shutdown"}};
        for (const auto& item : commands) {
            check(JsonReader(command({item.first}).request).object().at("command").text == item.second, "command mapping");
        }
        check(command({"stop"}).paste && command({"stop"}).quiet, "stop preserves paste");
        check(!command({"stop-recording"}).paste && !command({"stop-recording"}).quiet, "shell alias prints only");

        // Hotkey delivery must use the daemon's grant, and must not paste a
        // previous clipboard value if copying the new transcription fails.
        std::vector<std::string> delivery;
        auto copy = [&](const std::string& text) { delivery.push_back("copy:" + text); };
        auto send = [&](const std::string& request) {
            delivery.push_back(request);
            return std::string(R"({"ok":true})");
        };
        paste_text("Hello café 😀", copy, send);
        check(delivery == std::vector<std::string>{"copy:Hello café 😀", R"({"command":"paste_clipboard"})"},
              "copy must finish before asking the daemon to paste");
        delivery.clear();
        paste_text("", copy, send);
        check(delivery.empty(), "empty transcription must not paste the old clipboard");
        paste_text(" \t\n", copy, send);
        check(delivery.empty(), "whitespace transcription must not paste the old clipboard");
        rejects([&] {
            paste_text("new text", [](const std::string&) { throw std::runtime_error("pbcopy failed"); }, send);
        }, "copy failure must be reported");
        check(delivery.empty(), "copy failure must not send a paste shortcut");
        for (const char* response : {R"({"ok":false,"message":"Engine permission denied"})",
                                     R"({"ok":"true"})", R"({})", "not JSON"}) {
            delivery.clear();
            std::string failure;
            try {
                paste_text("saved text", copy, [&](const std::string&) { return std::string(response); });
            } catch (const std::runtime_error& error) { failure = error.what(); }
            check(failure.find("text copied, but automatic paste failed:") == 0,
                  "paste failure must preserve the successful copy and report failure");
            check(delivery == std::vector<std::string>{"copy:saved text"}, "failed paste must not copy again");
            if (std::string(response).find("Engine permission denied") != std::string::npos) {
                check(failure.find("Engine permission denied") != std::string::npos, "daemon denial reason lost");
            }
        }
        rejects([&] {
            paste_text("saved text", copy, [](const std::string&) -> std::string {
                throw std::runtime_error("daemon disconnected");
            });
        }, "paste transport failure must be reported");
        check(command({"history"}).request == R"({"command":"list_history","params":{"limit":50}})", "history default");
        check(command({"history", "00012"}).request == R"({"command":"list_history","params":{"limit":12}})", "history number normalization");
        check(command({"warm", "on"}).request == R"({"command":"set_warm_mode","params":{"enabled":true}})", "warm on");
        check(command({"warm", "off"}).request == R"({"command":"set_warm_mode","params":{"enabled":false}})", "warm off");
        check(command({"memory-management", "on"}).request == R"({"command":"set_automatic_memory_management","params":{"enabled":true}})", "memory management on");
        check(command({"memory-management", "off"}).request == R"({"command":"set_automatic_memory_management","params":{"enabled":false}})", "memory management off");
        rejects([&] { command({"memory-management"}); }, "missing memory management value accepted");
        rejects([&] { command({"memory-management", "maybe"}); }, "invalid memory management value accepted");
        check(command({"eject-model"}).request == R"({"command":"eject_model"})", "eject model");
        check(command({"f5-down"}).request == R"({"command":"start_recording","params":{"shortcut_event":"f5_down"}})", "F5 press event");
        check(command({"f5-up"}).request == R"({"command":"stop_recording","params":{"shortcut_event":"f5_up"}})", "F5 release event");
        check(command({"inactivity-timeout", "600"}).request == R"({"command":"set_inactivity_timeout","params":{"seconds":600}})", "idle timeout");
        rejects([&] { command({"inactivity-timeout", "0"}); }, "zero idle timeout accepted");
        check(command({"load-model", "Whisper Medium"}).request == R"({"command":"load_model","params":{"name":"Whisper Medium"}})", "model name");
        check(command({"select-model", "tiny"}).request == R"({"command":"select_model","params":{"name":"tiny"}})", "model selection");
        check(command({"select-model", "none"}).request == R"({"command":"select_model","params":{"name":""}})", "cleared model selection");
        check(command({"select-model", "say \"hi\""}).request == R"({"command":"select_model","params":{"name":"say \"hi\""}})", "model name escaping");
        check(command({"search-history", "say \"hi\"\n\\"}).request == R"({"command":"search_history","params":{"query":"say \"hi\"\u000a\\"}})", "search escaping");
        check(command({"list-audio-devices"}).request == R"({"command":"list_audio_devices"})", "audio device listing");
        check(command({"set-input-device", "BuiltInMicrophoneDevice"}).request ==
              R"({"command":"set_input_device","params":{"id":"BuiltInMicrophoneDevice"}})", "pinned microphone");
        check(command({"set-input-device", "default"}).request ==
              R"({"command":"set_input_device","params":{"id":""}})", "system default microphone");
        check(command({"set-input-device", "Mic \"x\""}).request ==
              R"({"command":"set_input_device","params":{"id":"Mic \"x\""}})", "microphone id escaping");
        for (auto args : {std::initializer_list<std::string>{"warm"}, {"warm", "maybe"}, {"history", "-1"}, {"history", "5oops"}, {"history", "2147483648"}, {"load-model"}, {"search-history", ""}, {"status", "extra"}, {"unknown"}, {"select-model"}, {"select-model", "a", "b"}, {"set-input-device"}, {"set-input-device", "a", "b"}}) {
            rejects([&] { command(args); }, "invalid CLI arguments accepted");
        }

        // A response larger than the old 64 KiB buffer, emitted in separate writes.
        int pair[2];
        check(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0, "socketpair");
        std::string response = "{\"ok\":true,\"text\":" + json_string(std::string(200000, 'x') + "\nend") + "}";
        pid_t child = fork();
        check(child >= 0, "fork");
        if (child == 0) {
            close(pair[0]);
            try {
                write_all(pair[1], response.substr(0, 9));
                write_all(pair[1], response.substr(9) + '\n');
                close(pair[1]);
                _exit(0);
            } catch (...) { _exit(1); }
        }
        close(pair[1]);
        check(read_response(pair[0]) == response, "large split response was truncated");
        close(pair[0]);
        int status = 0;
        check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "socket writer");

        std::ostringstream help;
        usage("saxdictationctl", help);
        check(help.str().find("status") != std::string::npos && help.str().find("SAXDICTATIOND_SOCKET") != std::string::npos, "usage lists commands and socket override");
        std::cout << "saxdictationctl tests passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
