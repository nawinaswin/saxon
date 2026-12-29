#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

volatile sig_atomic_t stop_requested = 0;

void handle_signal(int) {
    stop_requested = 1;
}

std::filesystem::path socket_path() {
    const char* home = std::getenv("HOME");
    if (home == nullptr || *home == '\0') {
        throw std::runtime_error("HOME is not set");
    }
    return std::filesystem::path(home) / "Library/Caches/SaxonKeyboardRouteProbe/events.sock";
}

void print_error(const std::string& action) {
    std::cerr << action << ": " << std::strerror(errno) << '\n';
}

bool write_all(int fd, const char* data, std::size_t length) {
    std::size_t offset = 0;
    while (offset < length) {
        const ssize_t written = ::send(fd, data + offset, length - offset, 0);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        offset += static_cast<std::size_t>(written);
    }
    return true;
}

int send_event(const std::string& event) {
    if (event != "down" && event != "up") {
        std::cerr << "Usage: SaxonKarabinerRouteProbe send down|up\n";
        return 64;
    }

    const auto path = socket_path();
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        print_error("Could not open the route-probe socket");
        return 1;
    }
    int no_sigpipe = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe));

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const std::string path_string = path.string();
    if (path_string.size() >= sizeof(address.sun_path)) {
        std::cerr << "Route-probe socket path is too long: " << path_string << '\n';
        ::close(fd);
        return 1;
    }
    std::memcpy(address.sun_path, path_string.c_str(), path_string.size() + 1);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        if (errno == ENOENT || errno == ECONNREFUSED) {
            std::cerr << "SaxonKarabinerRouteProbe is not running. Start it with: "
                      << "SaxonKarabinerRouteProbe serve\n";
        } else {
            print_error("Could not connect to the route-probe process");
        }
        ::close(fd);
        return 1;
    }

    const std::string message = event + "\n";
    const bool sent = write_all(fd, message.data(), message.size());
    ::shutdown(fd, SHUT_WR);
    ::close(fd);
    return sent ? 0 : 1;
}

std::string timestamp() {
    timeval now{};
    ::gettimeofday(&now, nullptr);
    std::tm local{};
    ::localtime_r(&now.tv_sec, &local);
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local);
    char output[48]{};
    std::snprintf(output, sizeof(output), "%s.%03d", buffer,
                  static_cast<int>(now.tv_usec / 1000));
    return output;
}

void log_event(const std::string& event, unsigned long long& count) {
    ++count;
    std::cout << '[' << timestamp() << "] key="
              << (event == "down" ? "dictation_down" : "dictation_up")
              << " count=" << count << std::endl;
}

bool prepare_socket_directory(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) {
        std::cerr << "Could not create route-probe cache directory: " << error.message() << '\n';
        return false;
    }
    if (std::filesystem::is_symlink(path.parent_path(), error)) {
        std::cerr << "Refusing a symlink as the route-probe cache directory: "
                  << path.parent_path() << '\n';
        return false;
    }
    if (::chmod(path.parent_path().c_str(), S_IRWXU) != 0) {
        print_error("Could not secure route-probe cache directory");
        return false;
    }
    return true;
}

int serve() {
    const auto path = socket_path();
    if (path.string().size() >= sizeof(sockaddr_un::sun_path)) {
        std::cerr << "Route-probe socket path is too long: " << path << '\n';
        return 1;
    }
    if (!prepare_socket_directory(path)) return 1;

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        print_error("Could not create the route-probe socket");
        return 1;
    }
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags >= 0) ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    const int status_flags = ::fcntl(fd, F_GETFL);
    if (status_flags >= 0) ::fcntl(fd, F_SETFL, status_flags | O_NONBLOCK);

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const std::string path_string = path.string();
    std::memcpy(address.sun_path, path_string.c_str(), path_string.size() + 1);

    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        if (errno == EADDRINUSE) {
            const int probe = ::socket(AF_UNIX, SOCK_STREAM, 0);
            sockaddr_un probe_address{};
            probe_address.sun_family = AF_UNIX;
            std::memcpy(probe_address.sun_path, path_string.c_str(), path_string.size() + 1);
            const int connected = probe < 0 ? -1 :
                ::connect(probe, reinterpret_cast<sockaddr*>(&probe_address), sizeof(probe_address));
            const int connect_error = errno;
            if (probe >= 0) ::close(probe);
            if (connected == 0) {
                std::cerr << "SaxonKarabinerRouteProbe is already running: " << path << '\n';
                ::close(fd);
                return 1;
            }
            if (connect_error != ECONNREFUSED && connect_error != ENOENT) {
                std::cerr << "Could not inspect the existing route-probe socket: " << path << '\n';
                ::close(fd);
                return 1;
            }
            if (::unlink(path.c_str()) != 0 ||
                ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
                print_error("Could not replace a stale route-probe socket");
                ::close(fd);
                return 1;
            }
        } else {
            print_error("Could not bind the route-probe socket");
            ::close(fd);
            return 1;
        }
    }
    if (::chmod(path.c_str(), S_IRUSR | S_IWUSR) != 0 || ::listen(fd, 8) != 0) {
        print_error("Could not prepare the route-probe socket");
        ::close(fd);
        ::unlink(path.c_str());
        return 1;
    }

    struct sigaction action{};
    action.sa_handler = handle_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    ::sigaction(SIGINT, &action, nullptr);
    ::sigaction(SIGTERM, &action, nullptr);

    std::cout << "Saxon Karabiner Route Probe ready; waiting for Dictation/F5 events."
              << std::endl;
    std::cout << "Stop with Control-C or SIGTERM." << std::endl;
    unsigned long long count = 0;

    while (!stop_requested) {
        pollfd listening{fd, POLLIN, 0};
        const int ready = ::poll(&listening, 1, 250);
        if (ready < 0) {
            if (errno == EINTR) continue;
            print_error("Route-probe poll failed");
            break;
        }
        if (ready == 0 || (listening.revents & POLLIN) == 0) continue;

        const int client = ::accept(fd, nullptr, nullptr);
        if (client < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            print_error("Could not accept a key event");
            continue;
        }

        timeval timeout{0, 250000};
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        char buffer[32]{};
        const ssize_t length = ::recv(client, buffer, sizeof(buffer) - 1, 0);
        ::close(client);
        if (length <= 0) continue;
        std::string event(buffer, static_cast<std::size_t>(length));
        while (!event.empty() && (event.back() == '\n' || event.back() == '\r')) {
            event.pop_back();
        }
        if (event == "down" || event == "up") {
            log_event(event, count);
        } else {
            std::cerr << "Ignored unknown route-probe message" << std::endl;
        }
    }

    ::close(fd);
    ::unlink(path.c_str());
    std::cout << "Saxon Karabiner Route Probe stopped cleanly." << std::endl;
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "serve") return serve();
        if (argc == 3 && std::string(argv[1]) == "send") return send_event(argv[2]);
        std::cerr << "Usage:\n"
                  << "  SaxonKarabinerRouteProbe serve\n"
                  << "  SaxonKarabinerRouteProbe send down|up\n";
        return 64;
    } catch (const std::exception& error) {
        std::cerr << "SaxonKarabinerRouteProbe: " << error.what() << '\n';
        return 1;
    }
}
