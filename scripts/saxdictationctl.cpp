// saxdictationctl — C++17 client for saxdictationd's JSON Lines socket protocol.
// Build: c++ -std=c++17 -O2 -o saxdictationctl scripts/saxdictationctl.cpp

#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

struct JsonValue {
    enum Type { Other, String, Boolean } type = Other;
    std::string text;
    bool boolean = false;
};

// Decode top-level response fields, validating and skipping nested values.
class JsonReader {
public:
    explicit JsonReader(const std::string& input) : input_(input) {}

    std::map<std::string, JsonValue> object() {
        std::map<std::string, JsonValue> fields;
        expect('{');
        if (!take('}')) {
            do {
                std::string key = string();
                expect(':');
                fields[key] = value(0);
            } while (take(','));
            expect('}');
        }
        whitespace();
        if (pos_ != input_.size()) invalid();
        return fields;
    }

private:
    const std::string& input_;
    size_t pos_ = 0;

    [[noreturn]] static void invalid() {
        throw std::runtime_error("invalid JSON response from daemon");
    }

    void whitespace() {
        while (pos_ < input_.size() &&
               (input_[pos_] == ' ' || input_[pos_] == '\t' ||
                input_[pos_] == '\r' || input_[pos_] == '\n')) ++pos_;
    }

    bool take(char c) {
        whitespace();
        if (pos_ < input_.size() && input_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    void expect(char c) {
        if (!take(c)) invalid();
    }

    unsigned hex4() {
        unsigned result = 0;
        for (int i = 0; i < 4; ++i) {
            if (pos_ == input_.size()) invalid();
            char c = input_[pos_++];
            unsigned digit;
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else invalid();
            result = result * 16 + digit;
        }
        return result;
    }

    static void appendUtf8(std::string& output, unsigned cp) {
        if (cp <= 0x7f) output += static_cast<char>(cp);
        else if (cp <= 0x7ff) {
            output += static_cast<char>(0xc0 | (cp >> 6));
            output += static_cast<char>(0x80 | (cp & 0x3f));
        } else if (cp <= 0xffff) {
            output += static_cast<char>(0xe0 | (cp >> 12));
            output += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            output += static_cast<char>(0x80 | (cp & 0x3f));
        } else {
            output += static_cast<char>(0xf0 | (cp >> 18));
            output += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
            output += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            output += static_cast<char>(0x80 | (cp & 0x3f));
        }
    }

    std::string string() {
        expect('"');
        std::string result;
        while (pos_ < input_.size()) {
            unsigned char c = input_[pos_++];
            if (c == '"') return result;
            if (c < 0x20) invalid();
            if (c != '\\') {
                result += static_cast<char>(c);
                continue;
            }
            if (pos_ == input_.size()) invalid();
            switch (input_[pos_++]) {
                case '"': result += '"'; break;
                case '\\': result += '\\'; break;
                case '/': result += '/'; break;
                case 'b': result += '\b'; break;
                case 'f': result += '\f'; break;
                case 'n': result += '\n'; break;
                case 'r': result += '\r'; break;
                case 't': result += '\t'; break;
                case 'u': {
                    unsigned cp = hex4();
                    if (cp >= 0xd800 && cp <= 0xdbff) {
                        if (input_.compare(pos_, 2, "\\u") != 0) invalid();
                        pos_ += 2;
                        unsigned low = hex4();
                        if (low < 0xdc00 || low > 0xdfff) invalid();
                        cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
                    } else if (cp >= 0xdc00 && cp <= 0xdfff) invalid();
                    appendUtf8(result, cp);
                    break;
                }
                default: invalid();
            }
        }
        invalid();
    }

    bool digit() const {
        return pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9';
    }

    void digits() {
        if (!digit()) invalid();
        while (digit()) ++pos_;
    }

    JsonValue value(unsigned depth) {
        if (depth > 128) invalid();
        whitespace();
        if (pos_ == input_.size()) invalid();
        if (input_[pos_] == '"') return {JsonValue::String, string(), false};
        if (take('{')) {
            if (!take('}')) {
                do {
                    string();
                    expect(':');
                    value(depth + 1);
                } while (take(','));
                expect('}');
            }
        } else if (take('[')) {
            if (!take(']')) {
                do { value(depth + 1); } while (take(','));
                expect(']');
            }
        } else if (input_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            return {JsonValue::Boolean, {}, true};
        } else if (input_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            return {JsonValue::Boolean, {}, false};
        } else if (input_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
        } else {
            // JSON numbers: optional sign, integer, fraction, exponent.
            if (input_[pos_] == '-') ++pos_;
            if (pos_ < input_.size() && input_[pos_] == '0') ++pos_;
            else digits();
            if (pos_ < input_.size() && input_[pos_] == '.') {
                ++pos_;
                digits();
            }
            if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
                ++pos_;
                if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) ++pos_;
                digits();
            }
        }
        return {};
    }
};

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
    std::string path = configured && *configured ? configured : "/tmp/saxdictationd.sock";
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

void paste_text(const std::string& text) {
    if (text.empty()) return;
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
    if (std::system("/usr/bin/osascript -e 'tell application \"System Events\" to keystroke \"v\" using command down' > /dev/null 2>&1") != 0) {
        throw std::runtime_error("text copied, but paste failed; check Accessibility permission");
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
    else if (action == "stop-capture") command = "stop_capture";
    else if (action == "transcribe-recording") command = "transcribe_recording";
    else if (action == "discard-recording") command = "discard_recording";
    else if (action == "status" || action == "shutdown") command = action;
    else if (action == "unload-model") command = "unload_model";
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
    } else if (action == "warm") {
        if (argc != 3 || (std::string(argv[2]) != "on" && std::string(argv[2]) != "off")) {
            throw std::runtime_error("warm requires on or off");
        }
        command = "set_warm_mode";
        params = std::string("{\"enabled\":") + (std::string(argv[2]) == "on" ? "true}" : "false}");
        expected_argc = 3;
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
    return {request + "}", action == "stop", action == "start" || action == "stop"};
}

void usage(const char* executable, std::ostream& out) {
    out << "Usage: " << executable << " <command> [arguments]\n"
        << "Commands:\n"
        << "  start | stop                 Record; stop copies and pastes transcription\n"
        << "  start-recording | stop-recording  Record and print the JSON response\n"
        << "  stop-capture                 Stop microphone; keep audio for later\n"
        << "  transcribe-recording         Transcribe saved audio with the loaded model\n"
        << "  discard-recording            Discard saved audio\n"
        << "  status\n  load-model <name>\n  unload-model\n  warm <on|off>\n"
        << "  list-models\n  max-models <1-16>\n  delete-model <name>\n"
        << "  select-model <name|none>\n"
        << "  retention <days|count> [value] [keep-audio|drop-audio]\n  get-retention\n"
        << "  list-audio-devices\n  set-input-device <id|default>\n"
        << "  get-recording <id>\n"
        << "  history [limit]\n  search-history <query>\n  shutdown\n"
        << "Set SAXDICTATIOND_SOCKET to override /tmp/saxdictationd.sock.\n";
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
        if (command.paste) paste_text(extract_text(fields));
        if (!command.quiet) std::cout << response << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return 1;
    }
}
