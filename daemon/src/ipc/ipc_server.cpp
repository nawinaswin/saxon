#include "ipc/ipc_server.h"
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <string>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/file.h>

namespace saxon {
namespace {

constexpr size_t MAX_CLIENTS = 64;
constexpr size_t MAX_REQUEST_SIZE = 1024 * 1024;

void writeResponse(int fd, const std::string& response) {
    size_t written = 0;
    while (written < response.size()) {
#ifdef MSG_NOSIGNAL
        ssize_t n = send(fd, response.data() + written, response.size() - written, MSG_NOSIGNAL);
#else
        // macOS sockets have SO_NOSIGPIPE set when they are accepted.
        ssize_t n = send(fd, response.data() + written, response.size() - written, 0);
#endif
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        written += static_cast<size_t>(n);
    }
}

// JSON-escape a message so an exception's text can be returned safely.
std::string jsonString(const std::string& value) {
    std::string result = "\"";
    for (unsigned char c : value) {
        switch (c) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buffer[7];
                    snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                    result += buffer;
                } else {
                    result += static_cast<char>(c);
                }
        }
    }
    return result + "\"";
}

}

IpcServer::IpcServer(const std::string& socket_path) : socket_path_(socket_path) {}

IpcServer::~IpcServer() {
    stop();
}

bool IpcServer::start(CommandHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) return true;

    handler_ = std::move(handler);
    struct LockFile {
        int fd;
        ~LockFile() { if (fd >= 0) close(fd); }
    } lease{open((socket_path_ + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600)};
    struct stat owner{};
    if (lease.fd < 0 || fstat(lease.fd, &owner) != 0 || owner.st_uid != getuid() ||
        flock(lease.fd, LOCK_EX | LOCK_NB) != 0) return false;
    if (lstat(socket_path_.c_str(), &owner) == 0) {
        if (!S_ISSOCK(owner.st_mode) || owner.st_uid != getuid()) return false;
        int probe = socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un existing{};
        existing.sun_family = AF_UNIX;
        if (probe < 0 || socket_path_.size() >= sizeof(existing.sun_path)) {
            if (probe >= 0) close(probe);
            return false;
        }
        memcpy(existing.sun_path, socket_path_.c_str(), socket_path_.size() + 1);
        int result = connect(probe, reinterpret_cast<sockaddr*>(&existing), sizeof(existing));
        int error = errno;
        close(probe);
        if (result == 0 || (error != ECONNREFUSED && error != ENOENT)) return false;
    }
    unlink(socket_path_.c_str());

    server_fd_ = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server_fd_ < 0) {
        perror("socket");
        return false;
    }

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (socket_path_.size() >= sizeof(addr.sun_path)) {
        close(server_fd_);
        server_fd_ = -1;
        return false;
    }
    memcpy(addr.sun_path, socket_path_.c_str(), socket_path_.size() + 1);

    if (bind(server_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        perror("bind");
        close(server_fd_);
        server_fd_ = -1;
        return false;
    }

    chmod(socket_path_.c_str(), 0600);
    if (listen(server_fd_, static_cast<int>(MAX_CLIENTS)) < 0) {
        perror("listen");
        close(server_fd_);
        server_fd_ = -1;
        unlink(socket_path_.c_str());
        return false;
    }
    int flags = fcntl(server_fd_, F_GETFL, 0);
    if (flags < 0 || fcntl(server_fd_, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(server_fd_);
        server_fd_ = -1;
        unlink(socket_path_.c_str());
        return false;
    }

    running_ = true;
    try {
        accept_thread_ = std::thread(&IpcServer::acceptLoop, this, server_fd_);
    } catch (...) {
        running_ = false;
        close(server_fd_);
        server_fd_ = -1;
        unlink(socket_path_.c_str());
        return false;
    }
    lock_fd_ = lease.fd;
    lease.fd = -1;
    return true;
}

void IpcServer::stop() {
    // Serialize start/stop without holding the mutex used by workers at exit.
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_.exchange(false)) return;

    shutdown(server_fd_, SHUT_RDWR);
    {
        std::lock_guard<std::mutex> clients_lock(clients_mutex_);
        for (const auto& client : clients_) {
            if (client->fd >= 0) shutdown(client->fd, SHUT_RDWR);
        }
    }

    if (accept_thread_.joinable()) accept_thread_.join();
    close(server_fd_);
    server_fd_ = -1;

    std::vector<std::unique_ptr<ClientWorker>> clients;
    {
        std::lock_guard<std::mutex> clients_lock(clients_mutex_);
        clients.swap(clients_);
    }
    for (const auto& client : clients) {
        if (client->thread.joinable()) client->thread.join();
    }
    unlink(socket_path_.c_str());
    if (lock_fd_ >= 0) close(lock_fd_);
    lock_fd_ = -1;
}

void IpcServer::reapClients() {
    for (auto it = clients_.begin(); it != clients_.end();) {
        if ((*it)->finished) {
            (*it)->thread.join();
            it = clients_.erase(it);
        } else {
            ++it;
        }
    }
}

void IpcServer::acceptLoop(int server_fd) {
    while (running_) {
        // The bounded poll also permits shutdown on platforms where shutting
        // down a listening socket does not wake an accept call.
        pollfd listener{server_fd, POLLIN, 0};
        int ready = poll(&listener, 1, 100);
        if (!running_) break;
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) continue;
        int client_fd = accept(server_fd, nullptr, nullptr);
        if (client_fd < 0) {
            if (!running_) break;
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            perror("accept");
            continue;
        }

        // Accepted sockets may inherit O_NONBLOCK on BSD platforms.
        int flags = fcntl(client_fd, F_GETFL, 0);
        if (flags < 0 || fcntl(client_fd, F_SETFL, flags & ~O_NONBLOCK) < 0) {
            close(client_fd);
            continue;
        }

#ifdef SO_NOSIGPIPE
        int no_sigpipe = 1;
        if (setsockopt(client_fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe)) < 0) {
            close(client_fd);
            continue;
        }
#endif

        std::lock_guard<std::mutex> lock(clients_mutex_);
        reapClients();
        if (!running_ || clients_.size() >= MAX_CLIENTS) {
            close(client_fd);
            continue;
        }

        auto client = std::make_unique<ClientWorker>();
        client->fd = client_fd;
        ClientWorker* worker = client.get();
        clients_.push_back(std::move(client));
        try {
            worker->thread = std::thread(&IpcServer::handleClient, this, worker);
        } catch (...) {
            close(client_fd);
            clients_.pop_back();
        }
    }
}

void IpcServer::handleClient(ClientWorker* client) {
    // Only this worker closes its fd; stop() can shutdown it under clients_mutex_.
    const int fd = client->fd;
    std::string request;
    bool complete = false;
    bool failed = false;
    char buffer[4096];
    while (running_ && !complete) {
        ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            failed = true;
            break;
        }
        if (n == 0) {
            complete = !request.empty(); // Also accept a half-closed final line.
            break;
        }
        const char* newline = static_cast<const char*>(memchr(buffer, '\n', static_cast<size_t>(n)));
        size_t length = newline ? static_cast<size_t>(newline - buffer) : static_cast<size_t>(n);
        if (request.size() + length > MAX_REQUEST_SIZE) {
            failed = true;
            break;
        }
        request.append(buffer, length);
        complete = newline != nullptr;
    }

    if (running_ && complete && !failed) {
        try {
            writeResponse(fd, handler_(request));
        } catch (const std::exception& error) {
            // Pass the reason through; a generic message leaves a failed model
            // load indistinguishable from any other internal failure.
            std::string message = error.what();
            std::string response = "{\"ok\":false,\"error\":\"internal_error\",\"message\":";
            writeResponse(fd, response + jsonString(message) + "}\n");
        } catch (...) {
            writeResponse(fd, "{\"ok\":false,\"error\":\"internal_error\",\"message\":\"Command failed\"}\n");
        }
    }

    std::lock_guard<std::mutex> lock(clients_mutex_);
    close(fd);
    client->fd = -1;
    client->finished = true;
}

}
