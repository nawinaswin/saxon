#include "daemon.h"
#include <iostream>
#include <cstring>
#include <csignal>
#include <thread>
#include <chrono>

namespace saxon {

static volatile std::sig_atomic_t g_shutdown_requested = 0;

static void signalHandler(int signal) {
    (void)signal;
    // Signal handlers must not lock or join worker threads. The main loop owns
    // orderly shutdown of capture, inference, and concurrent IPC clients.
    g_shutdown_requested = 1;
}

}

int main(int argc, char* argv[]) {
    using namespace saxon;

    std::string config_path;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_path = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            std::cout << "saxdictationd - Local macOS Saxon dictation daemon\n"
                      << "Usage: saxdictationd [--config <path>]\n";
            return 0;
        }
    }

    signal(SIGINT, signalHandler);
    signal(SIGTERM, signalHandler);

    std::cout << "Starting saxdictationd..." << std::endl;

    Daemon daemon;

    if (!daemon.initialize(config_path)) {
        std::cerr << "Failed to initialize daemon" << std::endl;
        return 1;
    }

    if (!daemon.start()) {
        std::cerr << "Failed to start daemon" << std::endl;
        return 1;
    }

    std::cout << "saxdictationd is running" << std::endl;

    while (!g_shutdown_requested && daemon.isRunning() && !daemon.shouldShutdown()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    std::cout << "saxdictationd shutting down" << std::endl;
    daemon.stop();
    return 0;
}
