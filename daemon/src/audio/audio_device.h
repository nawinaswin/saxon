#pragma once

#include <string>
#include <vector>

namespace saxon {

// One microphone the daemon can record from. The identifier is the CoreAudio
// device UID, which survives a reboot and a change in enumeration order, so a
// saved preference keeps pointing at the same physical microphone.
struct AudioInputDevice {
    std::string id;
    std::string name;
    // True for the microphone macOS currently routes to by default. The
    // default is the only entry that follows the user plugging in headphones.
    bool is_default = false;
    // True for built-in microphones such as the internal MacBook microphone.
    bool is_built_in = false;
};

// The system's input devices. Empty on platforms without CoreAudio, and
// empty with the default marked when the default device cannot be read.
std::vector<AudioInputDevice> listAudioInputDevices();

// The display name behind a saved device id, or an empty string when the id is
// unknown to the system. FFmpeg's avfoundation input accepts a device name, so
// the daemon resolves the id here instead of handing FFmpeg an id it cannot use.
std::string audioInputDeviceName(const std::string& id);

// The FFmpeg avfoundation input spec for a device id. An empty id means "follow
// the system default", which is the argument the daemon has always used and
// which keeps working when headphones appear. A named device leaves the video
// half empty so only the chosen microphone is opened.
std::string avfoundationInputSpec(const std::string& id);

}
