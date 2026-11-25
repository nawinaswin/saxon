#include "app/daemon.h"
#include "models/memory_pressure.h"
#include <iostream>
#include <cstring>
#include <cstdlib>
#include <csignal>
#include <thread>
#include <chrono>
#include <sys/stat.h>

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
    umask(0077); // Config, history, audio and diagnostics are user-private.

    std::string config_path;
    bool debug = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_path = argv[++i];
        } else if (strcmp(argv[i], "--debug") == 0) {
            // Turns on the global debug switch for this run, which includes the
            // audio rate guard. It overrides the config file either way.
            debug = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            std::cout << "saxdictationd - Local macOS Saxon dictation daemon\n"
                      << "Usage: saxdictationd [--config <path>] [--debug]\n"
                      << "\n"
                      << "  --config <path>  Read configuration from this file\n"
                      << "  --debug          Enable debug output and the audio rate\n"
                      << "                   guard, which corrects a capture whose\n"
                      << "                   delivered sample rate disagrees with the\n"
                      << "                   rate it was labelled with\n";
            return 0;
        }
    }

    // SAXON_DEBUG is the same switch for launchd, which cannot pass arguments
    // without editing the plist.
    if (std::getenv("SAXON_DEBUG") != nullptr) debug = true;

    signal(SIGINT, signalHandler);
    signal(SIGTERM, signalHandler);

    std::cout << "Starting saxdictationd..." << std::endl;

    MemoryPressureMonitor memory_pressure;
    Daemon daemon;

    if (!daemon.initialize(config_path, debug, memory_pressure.isHigh())) {
        std::cerr << "Failed to initialize daemon" << std::endl;
        return 1;
    }

    if (!daemon.start()) {
        std::cerr << "Failed to start daemon" << std::endl;
        return 1;
    }

    std::cout << "saxdictationd is running" << std::endl;

    while (!g_shutdown_requested && daemon.isRunning() && !daemon.shouldShutdown()) {
        daemon.logCaptureDiagnostics();
        daemon.maintainModels(memory_pressure.isHigh());
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    std::cout << "saxdictationd shutting down" << std::endl;
    daemon.stop();
    return 0;
}
