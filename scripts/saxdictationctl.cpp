// saxdictationctl — C++17 client for saxdictationd's JSON Lines socket protocol.
// Build: c++ -std=c++17 -O2 -o saxdictationctl scripts/saxdictationctl.cpp

#include "../daemon/src/ipc/json_response.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

using saxon::JsonReader;
using saxon::JsonValue;

std::string json_string(const std::string& input) {
    static const char hex[] = "0123456789abcdef";
    std::string result = "\"";
    for (unsigned char c : input) {
        if (c == '"' || c == '\\') {
            result += '\\';
            result += static_cast<char>(c);
        } else if (c < 0x20) {
            result += "\\u00";
            result += hex[c >> 4];
            result += hex[c & 15];
        } else result += static_cast<char>(c);
    }
    return result + '"';
}

std::string extract_text(const std::map<std::string, JsonValue>& fields) {
    for (const char* key : {"transcription", "text"}) {
        auto it = fields.find(key);
        if (it != fields.end() && it->second.type == JsonValue::String) return it->second.text;
    }
    return {};
}

bool already_typed(const std::map<std::string, JsonValue>& fields) {
    const auto delivery = fields.find("delivery");
    return delivery != fields.end() && delivery->second.type == JsonValue::String && delivery->second.text == "typed";
}

void write_all(int fd, const std::string& data) {
    size_t offset = 0;
    while (offset < data.size()) {
        ssize_t n = write(fd, data.data() + offset, data.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("cannot write: " + std::string(std::strerror(errno)));
        offset += static_cast<size_t>(n);
    }
}

std::string read_response(int fd) {
    std::string response;
    char buffer[8192];
    while (true) {
        ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) throw std::runtime_error("cannot read from socket: " + std::string(std::strerror(errno)));
        if (n == 0) break;
        response.append(buffer, static_cast<size_t>(n));
        size_t newline = response.find('\n', response.size() - static_cast<size_t>(n));
        if (newline != std::string::npos) {
            response.resize(newline);
            break;
        }
    }
    if (response.empty()) throw std::runtime_error("daemon returned an empty response");
    return response;
}

std::string send_command(const std::string& request) {
    const char* configured = std::getenv("SAXDICTATIOND_SOCKET");
    // DICTATIOND_SOCKET is the pre-rename name. Honouring it costs nothing and
    // keeps a stale shell profile from silently failing against the new socket.
    if (!configured || !*configured) configured = std::getenv("DICTATIOND_SOCKET");
#ifndef SAXON_PROFILE_NAME
#define SAXON_PROFILE_NAME "release"
#endif
    std::string path = configured && *configured ? configured :
        "/tmp/saxon-" + std::to_string(getuid()) + "-" + SAXON_PROFILE_NAME + "/daemon.sock";
    sockaddr_un addr{};
    if (path.size() >= sizeof(addr.sun_path)) throw std::runtime_error("socket path is too long");
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    int sock = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sock < 0) throw std::runtime_error("cannot create socket: " + std::string(std::strerror(errno)));
    try {
        if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            throw std::runtime_error("cannot connect to daemon at " + path + ": " + std::strerror(errno));
        }
        write_all(sock, request + '\n');
        std::string response = read_response(sock);
        close(sock);
        return response;
    } catch (...) {
        close(sock);
        throw;
    }
}

void copy_text(const std::string& text) {
    int pipefd[2];
    if (pipe(pipefd) < 0) throw std::runtime_error("cannot create clipboard pipe");
    pid_t pid = fork();
    if (pid == 0) {
        close(pipefd[1]);
        if (dup2(pipefd[0], STDIN_FILENO) < 0) _exit(127);
        close(pipefd[0]);
        execl("/usr/bin/pbcopy", "pbcopy", static_cast<char*>(nullptr));
        _exit(127);
    }
    close(pipefd[0]);
    if (pid < 0) {
        close(pipefd[1]);
        throw std::runtime_error("cannot start pbcopy");
    }
    std::string copy_error;
    try { write_all(pipefd[1], text); }
    catch (const std::exception& e) { copy_error = e.what(); }
    close(pipefd[1]);
    int status = 0;
    pid_t waited;
    do { waited = waitpid(pid, &status, 0); } while (waited < 0 && errno == EINTR);
    if (!copy_error.empty()) throw std::runtime_error(copy_error);
    if (waited < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        throw std::runtime_error("pbcopy failed");
    }
}

void paste_text(const std::string& text,
                const std::function<void(const std::string&)>& copy = copy_text,
                const std::function<std::string(const std::string&)>& send = send_command) {
    if (std::all_of(text.begin(), text.end(), [](unsigned char character) {
            return std::isspace(character);
        })) return;
    copy(text);
    // The daemon owns the Accessibility grant. Ask that same process to paste
    // after pbcopy has finished, including when Karabiner launches this client.
    try {
        auto fields = JsonReader(send(R"({"command":"paste_clipboard"})")).object();
        auto ok = fields.find("ok");
        if (ok == fields.end() || ok->second.type != JsonValue::Boolean) {
            throw std::runtime_error("daemon paste response is missing a boolean ok field");
        }
        if (!ok->second.boolean) {
            auto message = fields.find("message");
            throw std::runtime_error(message != fields.end() && message->second.type == JsonValue::String
                ? message->second.text : "daemon refused the paste shortcut");
        }
    } catch (const std::exception& error) {
        throw std::runtime_error("text copied, but automatic paste failed: " + std::string(error.what()));
    }
}

struct Command {
    std::string request;
    bool paste = false;
    bool quiet = false;
};

Command make_command(int argc, char* argv[]) {
    std::string action = argv[1];
    std::string command;
    std::string params;
    int expected_argc = 2;
    if (action == "start" || action == "start-recording") command = "start_recording";
    else if (action == "stop" || action == "stop-recording") command = "stop_recording";
    else if (action == "f5-down") {
        command = "start_recording";
        params = R"({"shortcut_event":"f5_down"})";
    } else if (action == "f5-up") {
        command = "stop_recording";
        params = R"({"shortcut_event":"f5_up"})";
    }
    else if (action == "stop-capture") command = "stop_capture";
    else if (action == "transcribe-recording") command = "transcribe_recording";
    else if (action == "discard-recording") command = "discard_recording";
    else if (action == "status" || action == "shutdown") command = action;
    else if (action == "permissions") command = "get_input_injection";
    else if (action == "unload-model") command = "unload_model";
    else if (action == "eject-model") command = "eject_model";
    else if (action == "list-models") command = "list_models";
    else if (action == "load-model" || action == "delete-model" || action == "search-history") {
        if (argc != 3 || !*argv[2]) throw std::runtime_error(action + " requires one nonempty argument");
        command = action == "search-history" ? "search_history"
                   : action == "load-model" ? "load_model" : "delete_model";
        params = "{\"" + std::string(action == "search-history" ? "query" : "name") + "\":" + json_string(argv[2]) + "}";
        expected_argc = 3;
    } else if (action == "select-model") {
        // select-model <name>, or "none" to clear the saved choice.
        if (argc != 3) throw std::runtime_error("select-model requires a model name or 'none'");
        command = "select_model";
        params = "{\"name\":" + json_string(std::string(argv[2]) == "none" ? "" : argv[2]) + "}";
        expected_argc = 3;
    } else if (action == "inactivity-timeout") {
        if (argc != 3) throw std::runtime_error("inactivity-timeout requires seconds between 60 and 3600");
        int seconds = 0;
        const auto arg = std::string(argv[2]);
        const auto parsed = std::from_chars(arg.data(), arg.data() + arg.size(), seconds);
        if (parsed.ec != std::errc() || parsed.ptr != arg.data() + arg.size() || seconds < 60 || seconds > 3600)
            throw std::runtime_error("inactivity-timeout requires seconds between 60 and 3600");
        command = "set_inactivity_timeout";
        params = "{\"seconds\":" + std::to_string(seconds) + "}";
        expected_argc = 3;
    } else if (action == "max-models") {
        if (argc != 3) throw std::runtime_error("max-models requires a whole number between 1 and 16");
        int max = 0;
        auto arg = std::string(argv[2]);
        auto parsed = std::from_chars(arg.data(), arg.data() + arg.size(), max);
        if (parsed.ec != std::errc() || parsed.ptr != arg.data() + arg.size() || max < 1 || max > 16) {
            throw std::runtime_error("max-models requires a whole number between 1 and 16");
        }
        command = "set_max_models";
        params = "{\"max\":" + std::to_string(max) + "}";
        expected_argc = 3;
    } else if (action == "retention") {
        // retention <days|count> [value] [keep-audio|drop-audio]
        std::string mode;
        if (argc < 3 || argc > 5) {
            throw std::runtime_error("usage: retention <days|count> [value] [keep-audio|drop-audio]");
        }
        mode = argv[2];
        if (mode != "days" && mode != "count") {
            throw std::runtime_error("retention requires days or count");
        }
        params = "{\"mode\":" + json_string(mode);

        if (argc >= 4) {
            int value = 0;
            std::string raw = argv[3];
            auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), value);
            if (parsed.ec != std::errc() || parsed.ptr != raw.data() + raw.size() || value < 0) {
                throw std::runtime_error("retention requires a nonnegative whole number");
            }
            params += mode == "days" ? ",\"days\":" + std::to_string(value)
                                     : ",\"count\":" + std::to_string(value);
        }
        if (argc == 5) {
            std::string audio = argv[4];
            if (audio != "keep-audio" && audio != "drop-audio") {
                throw std::runtime_error("audio flag must be keep-audio or drop-audio");
            }
            params += std::string(",\"retain_audio\":") + (audio == "keep-audio" ? "true" : "false");
        }
        params += "}";
        command = "set_retention";
        expected_argc = argc;
    } else if (action == "get-retention") {
        command = "get_retention";
    } else if (action == "list-audio-devices") {
        command = "list_audio_devices";
    } else if (action == "set-input-device") {
        // set-input-device <id>, or "default" to follow the system choice.
        if (argc != 3) throw std::runtime_error("set-input-device requires a device id or 'default'");
        std::string id = std::string(argv[2]) == "default" ? "" : argv[2];
        command = "set_input_device";
        params = "{\"id\":" + json_string(id) + "}";
        expected_argc = 3;
    } else if (action == "get-recording") {
        if (argc != 3) throw std::runtime_error("get-recording requires an entry id");
        std::string raw = argv[2];
        int id = 0;
        auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), id);
        if (parsed.ec != std::errc() || parsed.ptr != raw.data() + raw.size() || id < 0) {
            throw std::runtime_error("get-recording requires a nonnegative entry id");
        }
        command = "get_recording";
        params = "{\"id\":" + std::to_string(id) + "}";
        expected_argc = 3;
    } else if (action == "warm" || action == "memory-management") {
        if (argc != 3 || (std::string(argv[2]) != "on" && std::string(argv[2]) != "off")) {
            throw std::runtime_error(action + " requires on or off");
        }
        command = action == "warm" ? "set_warm_mode" : "set_automatic_memory_management";
        params = std::string("{\"enabled\":") + (std::string(argv[2]) == "on" ? "true}" : "false}");
        expected_argc = 3;
    } else if (action == "engine") {
        // engine, or engine <whisper|voz> to choose the local engine.
        if (argc == 2) {
            command = "get_engine";
        } else if (argc == 3) {
            std::string engine = argv[2];
            if (engine != "whisper" && engine != "voz") {
                throw std::runtime_error("engine must be whisper or voz");
            }
            command = "set_engine";
            params = "{\"engine\":" + json_string(engine) + "}";
            expected_argc = 3;
        } else {
            throw std::runtime_error("usage: engine <whisper|voz>");
        }
    } else if (action == "voz-status") {
        command = "voz_status";
    } else if (action == "voz-download") {
        command = "voz_download";
    } else if (action == "cloud") {
        // cloud <status|enable|disable|test|clear-key|provider|key|model|prompt>
        if (argc < 3) {
            throw std::runtime_error(
                "usage: cloud <status|enable|disable|test|clear-key|provider|key|model|prompt>");
        }
        std::string subcommand = argv[2];
        if (subcommand == "status") {
            command = "get_cloud";
            expected_argc = 3;
        } else if (subcommand == "enable" || subcommand == "disable") {
            command = "set_cloud";
            params = std::string("{\"enabled\":") + (subcommand == "enable" ? "true}" : "false}");
            expected_argc = 3;
        } else if (subcommand == "clear-key") {
            command = "clear_cloud_api_key";
            expected_argc = 3;
        } else if (subcommand == "test") {
            command = "test_cloud";
            expected_argc = 3;
        } else if (subcommand == "provider") {
            // cloud provider <id> [base-url]
            if (argc < 4 || argc > 5) {
                throw std::runtime_error("usage: cloud provider <groq|openai|custom> [base-url]");
            }
            command = "set_cloud";
            params = "{\"provider\":" + json_string(argv[3]);
            if (argc == 5) {
                params += ",\"base_url\":" + json_string(argv[4]);
            }
            params += "}";
            expected_argc = argc;
        } else if (subcommand == "key") {
            if (argc != 4) throw std::runtime_error("usage: cloud key <api-key>");
            std::string key = argv[3];
            // The key is on the command line, so it is erased from this process's
            // argument vector as soon as it has been copied out. That is not a
            // defence on its own, but it keeps it out of anything that dumps the
            // argument list later in this process's life.
            argv[3][0] = '\0';
            command = "set_cloud";
            params = "{\"api_key\":" + json_string(key) + "}";
            expected_argc = 4;
        } else if (subcommand == "model") {
            // cloud model <short> [long] [threshold-seconds]
            if (argc < 4 || argc > 6) {
                throw std::runtime_error(
                    "usage: cloud model <name> [long-model-name] [threshold-seconds]");
            }
            command = "set_cloud";
            params = "{\"model\":" + json_string(argv[3]);
            if (argc >= 5) {
                params += ",\"long_model\":" + json_string(argv[4]);
            }
            if (argc == 6) {
                std::string raw = argv[5];
                int seconds = 0;
                auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), seconds);
                if (parsed.ec != std::errc() || parsed.ptr != raw.data() + raw.size() ||
                    seconds < 0 || seconds > 86400) {
                    throw std::runtime_error("the long-recording threshold must be 0 to 86400 seconds");
                }
                params += ",\"long_recording_seconds\":" + std::to_string(seconds);
            }
            params += "}";
            expected_argc = argc;
        } else if (subcommand == "prompt") {
            // cloud prompt <text>, where "-" clears it.
            if (argc != 4) throw std::runtime_error("usage: cloud prompt <text> (or - to clear)");
            command = "set_cloud";
            std::string text = std::string(argv[3]) == "-" ? "" : argv[3];
            params = "{\"prompt\":" + json_string(text) + "}";
            expected_argc = 4;
        } else {
            throw std::runtime_error("unknown cloud subcommand: " + subcommand);
        }
    } else if (action == "history") {
        int limit = 50;
        if (argc == 3) {
            std::string arg = argv[2];
            auto parsed = std::from_chars(arg.data(), arg.data() + arg.size(), limit);
            if (parsed.ec != std::errc() || parsed.ptr != arg.data() + arg.size() || limit < 0) {
                throw std::runtime_error("history limit must be a nonnegative integer");
            }
            expected_argc = 3;
        }
        command = "list_history";
        params = "{\"limit\":" + std::to_string(limit) + "}";
    } else throw std::runtime_error("unknown command: " + action);
    if (argc != expected_argc) throw std::runtime_error("unexpected arguments for " + action);
    std::string request = "{\"command\":" + json_string(command);
    if (!params.empty()) request += ",\"params\":" + params;
    const bool stopAction = action == "stop" || action == "f5-up";
    const bool holdToTalkAction = action == "start" || action == "stop" ||
                                  action == "f5-down" || action == "f5-up";
    return {request + "}", stopAction, holdToTalkAction};
}

void usage(const char* executable, std::ostream& out) {
    out << "Usage: " << executable << " <command> [arguments]\n"
        << "Commands:\n"
        << "  start | stop                 Record; stop copies and pastes transcription\n"
        << "  f5-down | f5-up             F5 recording with shortcut activity reporting\n"
        << "  start-recording | stop-recording  Record and print the JSON response\n"
        << "  stop-capture                 Stop microphone; keep audio for later\n"
        << "  transcribe-recording         Transcribe saved audio with the loaded model\n"
        << "  discard-recording            Discard saved audio\n"
        << "  status\n  load-model <name>\n  unload-model\n  eject-model\n  warm <on|off>\n  memory-management <on|off>\n  inactivity-timeout <seconds>\n"
        << "  permissions                  Read typing access without prompting\n"
        << "  list-models\n  max-models <1-16>\n  delete-model <name>\n"
        << "  select-model <name|none>\n"
        << "  engine <whisper|voz>\n"
        << "  voz-status\n  voz-download\n"
        << "  retention <days|count> [value] [keep-audio|drop-audio]\n  get-retention\n"
        << "  list-audio-devices\n  set-input-device <id|default>\n"
        << "  cloud status|enable|disable|test|clear-key\n"
        << "  cloud provider <groq|openai|custom> [base-url]\n"
        << "  cloud key <api-key>\n"
        << "  cloud model <name> [long-model-name] [threshold-seconds]\n"
        << "  cloud prompt <text, or - to clear>\n"
        << "  get-recording <id>\n"
        << "  history [limit]\n  search-history <query>\n  shutdown\n"
        << "Set SAXDICTATIOND_SOCKET to override this profile's per-user socket.\n";
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h")) {
        usage(argv[0], std::cout);
        return 0;
    }
    if (argc < 2) {
        usage(argv[0], std::cerr);
        return 1;
    }
    std::signal(SIGPIPE, SIG_IGN);
    try {
        Command command = make_command(argc, argv);
        std::string response = send_command(command.request);
        auto fields = JsonReader(response).object();
        auto ok = fields.find("ok");
        if (ok == fields.end() || ok->second.type != JsonValue::Boolean) {
            throw std::runtime_error("daemon response is missing a boolean ok field");
        }
        if (!ok->second.boolean) {
            std::cerr << response << '\n';
            return 1;
        }
        if (command.paste && !already_typed(fields)) paste_text(extract_text(fields));
        if (!command.quiet) std::cout << response << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return 1;
    }
}
