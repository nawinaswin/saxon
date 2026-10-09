#pragma once

#include <string>
#include <functional>
#include <memory>
#include <thread>
#include <mutex>
#include <atomic>
#include <vector>

namespace saxon {

struct DaemonStatus {
    std::string state;
    std::string model;
    std::string model_path;
    bool warm = false;
    bool recording = false;
};

using CommandHandler = std::function<std::string(const std::string& request_json)>;

class IpcServer {
public:
    explicit IpcServer(const std::string& socket_path);
    ~IpcServer();

    bool start(CommandHandler handler);
    void stop();

    bool isRunning() const { return running_.load(); }

private:
    struct ClientWorker {
        int fd = -1;
        bool finished = false;
        std::thread thread;
    };

    void acceptLoop(int server_fd);
    void handleClient(ClientWorker* client);
    void reapClients(); // Called with clients_mutex_ held.

    std::string socket_path_;
    CommandHandler handler_;
    std::thread accept_thread_;
    mutable std::mutex mutex_;
    std::mutex clients_mutex_;
    std::vector<std::unique_ptr<ClientWorker>> clients_;
    std::atomic<bool> running_{false};
    int server_fd_ = -1;
    int lock_fd_ = -1;
};

}
