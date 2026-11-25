#include "ipc/ipc_server.h"
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using namespace std::chrono_literals;

namespace saxon {
namespace {

struct TempSocket {
    std::string directory;
    std::string path;

    TempSocket() {
        char pattern[] = "/tmp/saxon-ipc-XXXXXX";
        char* result = mkdtemp(pattern);
        assert(result);
        directory = result;
        path = directory + "/socket";
    }

    ~TempSocket() {
        unlink(path.c_str());
        unlink((path + ".lock").c_str());
        rmdir(directory.c_str());
    }
};

int connectClient(const std::string& path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(fd >= 0);
    timeval timeout{2, 0};
    assert(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
    assert(setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    assert(path.size() < sizeof(addr.sun_path));
    memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    assert(connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    return fd;
}

void sendAll(int fd, const std::string& request) {
    size_t sent = 0;
    while (sent < request.size()) {
        ssize_t n = send(fd, request.data() + sent, request.size() - sent, 0);
        if (n < 0 && errno == EINTR) continue;
        assert(n > 0);
        sent += static_cast<size_t>(n);
    }
}

std::string readResponse(int fd) {
    std::string response;
    char buffer[8192];
    for (;;) {
        ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        assert(n >= 0);
        if (n == 0) return response;
        response.append(buffer, static_cast<size_t>(n));
    }
}

std::string request(const std::string& path, const std::string& body) {
    int fd = connectClient(path);
    sendAll(fd, body + "\n");
    std::string response = readResponse(fd);
    close(fd);
    return response;
}

}

void test_concurrent_requests() {
    TempSocket socket;
    IpcServer server(socket.path);
    std::promise<void> slow_started;
    std::promise<void> release_slow;
    auto started = slow_started.get_future();
    auto release = release_slow.get_future().share();
    assert(server.start([&](const std::string& command) {
        if (command == "slow") {
            slow_started.set_value();
            release.wait();
        }
        return command + "\n";
    }));

    int slow = connectClient(socket.path);
    sendAll(slow, "slow\n");
    assert(started.wait_for(2s) == std::future_status::ready);
    // A capture command must return while another client is still loading a model.
    assert(request(socket.path, "quick") == "quick\n");
    release_slow.set_value();
    assert(readResponse(slow) == "slow\n");
    close(slow);
    server.stop();
}

void test_fragmented_request_and_large_response() {
    TempSocket socket;
    IpcServer server(socket.path);
    std::atomic<int> calls{0};
    std::string expected = "{\"command\":\"status\"}";
    std::string response = "{\"ok\":true,\"text\":\"" + std::string(2 * 1024 * 1024, 'x') + "\"}\n";
    assert(server.start([&](const std::string& command) {
        assert(command == expected);
        ++calls;
        return response;
    }));

    int fd = connectClient(socket.path);
    sendAll(fd, "{\"command\":");
    pollfd pending{fd, POLLIN, 0};
    assert(poll(&pending, 1, 100) == 0);
    assert(calls == 0);
    sendAll(fd, "\"status\"}");
    assert(poll(&pending, 1, 100) == 0);
    assert(calls == 0);
    sendAll(fd, "\n");
    assert(readResponse(fd) == response);
    assert(calls == 1);
    close(fd);
    server.stop();
}

void test_disconnected_client() {
    TempSocket socket;
    IpcServer server(socket.path);
    std::promise<void> started;
    std::promise<void> release;
    auto started_future = started.get_future();
    auto release_future = release.get_future().share();
    assert(server.start([&](const std::string& command) {
        if (command == "disconnect") {
            started.set_value();
            release_future.wait();
        }
        return "{\"ok\":true}\n";
    }));
    int fd = connectClient(socket.path);
    sendAll(fd, "disconnect\n");
    assert(started_future.wait_for(2s) == std::future_status::ready);
    close(fd);
    release.set_value();
    assert(request(socket.path, "still running") == "{\"ok\":true}\n");
    // Join the disconnected worker to ensure its response write was attempted.
    server.stop();
}

void test_shutdown_unblocks_clients_and_restart() {
    TempSocket socket;
    IpcServer server(socket.path);
    std::atomic<int> calls{0};
    assert(server.start([&](const std::string& command) -> std::string {
        ++calls;
        if (command == "large") return std::string(8 * 1024 * 1024, 'x');
        return "ok\n";
    }));
    int stalled_reader = connectClient(socket.path);
    sendAll(stalled_reader, "large\n");
    char byte;
    assert(read(stalled_reader, &byte, 1) == 1);
    int idle = connectClient(socket.path);
    sendAll(idle, "incomplete request");
    assert(request(socket.path, "barrier") == "ok\n");
    auto stopped = std::async(std::launch::async, [&] { server.stop(); });
    assert(stopped.wait_for(2s) == std::future_status::ready);
    stopped.get();
    assert(calls == 2);
    assert(!server.isRunning());
    ssize_t n = read(idle, &byte, 1);
    assert(n == 0 || (n < 0 && errno == ECONNRESET));
    close(idle);
    close(stalled_reader);

    assert(server.start([](const std::string& command) { return command + "\n"; }));
    assert(request(socket.path, "restarted") == "restarted\n");
    server.stop();
    server.stop();
}

void test_completed_workers_are_reaped() {
    TempSocket socket;
    IpcServer server(socket.path);
    assert(server.start([](const std::string& command) { return command + "\n"; }));
    // More requests than the simultaneous client cap must continue to work.
    for (int i = 0; i < 160; ++i) {
        assert(request(socket.path, "next") == "next\n");
    }
    server.stop();
}

void test_half_closed_request_and_handler_failure() {
    TempSocket socket;
    IpcServer server(socket.path);
    assert(server.start([](const std::string& command) -> std::string {
        if (command == "throw") throw std::runtime_error("test failure");
        return command + "\n";
    }));
    int fd = connectClient(socket.path);
    sendAll(fd, "final request without newline");
    assert(shutdown(fd, SHUT_WR) == 0);
    assert(readResponse(fd) == "final request without newline\n");
    close(fd);
    assert(request(socket.path, "throw").find("\"error\":\"internal_error\"") != std::string::npos);
    assert(request(socket.path, "after error") == "after error\n");
    server.stop();
}

}

int main() {
    // The server must suppress SIGPIPE per socket rather than rely on the launcher.
    signal(SIGPIPE, SIG_DFL);
    {
        saxon::TempSocket socket;
        saxon::IpcServer first(socket.path), second(socket.path);
        assert(first.start([](const std::string&) { return "first\n"; }));
        assert(!second.start([](const std::string&) { return "second\n"; }));
        assert(saxon::request(socket.path, "status") == "first\n");
        first.stop();
        assert(second.start([](const std::string&) { return "second\n"; }));
        second.stop();
    }
    saxon::test_concurrent_requests();
    std::cout << "  concurrent requests: PASS" << std::endl;
    saxon::test_fragmented_request_and_large_response();
    std::cout << "  fragmented request and large response: PASS" << std::endl;
    saxon::test_disconnected_client();
    std::cout << "  disconnected client: PASS" << std::endl;
    saxon::test_shutdown_unblocks_clients_and_restart();
    std::cout << "  shutdown and restart: PASS" << std::endl;
    saxon::test_completed_workers_are_reaped();
    std::cout << "  completed workers reaped: PASS" << std::endl;
    saxon::test_half_closed_request_and_handler_failure();
    std::cout << "  half-closed request and handler failure: PASS" << std::endl;
    return 0;
}
