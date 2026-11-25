#include "audio/audio_capture.h"
#include "audio/audio_device.h"

#include <cassert>
#include <chrono>
#include <cerrno>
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

int main() {
    // An empty id means "follow the system default", which is the argument the
    // daemon has always used and must not drift.
    assert(avfoundationInputSpec("") == ":0");
    assert(audioInputDeviceName("") == "");

    // An id no attached device answers to falls back to the system default
    // rather than breaking recording on an unplugged microphone.
    assert(avfoundationInputSpec("definitely-not-a-device") == ":0");

    auto devices = listAudioInputDevices();
    assert(!devices.empty());
    int defaults = 0;
    for (const auto& device : devices) {
        // Every listed device must be usable: it has an id to save and a name
        // FFmpeg can be given.
        assert(!device.id.empty());
        assert(!device.name.empty());
        assert(audioInputDeviceName(device.id) == device.name);
        assert(avfoundationInputSpec(device.id) == ":" + device.name);
        if (device.is_default) ++defaults;
    }
    // At most one device can be the default; on a machine with no input it is
    // none, which is why this is not asserted to be exactly one.
    assert(defaults <= 1);

    std::cout << "Audio device selection tests passed (" << devices.size() << " microphones)\n";
    return 0;
}
