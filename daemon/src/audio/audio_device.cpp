#include "audio/audio_device.h"

#ifdef __APPLE__
#include <CoreAudio/CoreAudio.h>
#endif

namespace saxon {

#ifdef __APPLE__

namespace {

// Copy a CoreAudio-owned CFString into a std::string before releasing it, so
// no CoreAudio object outlives the call that produced it.
std::string toStdString(CFStringRef value) {
    if (value == nullptr) return "";
    char buffer[512] = {0};
    if (CFStringGetCString(value, buffer, sizeof(buffer), kCFStringEncodingUTF8) == 0) {
        return "";
    }
    return std::string(buffer);
}

std::string deviceName(AudioObjectID device) {
    CFStringRef name = nullptr;
    AudioObjectPropertyAddress address = {
        kAudioObjectPropertyName,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 size = sizeof(name);
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &name) != noErr) {
        return "";
    }
    std::string result = toStdString(name);
    CFRelease(name);
    return result;
}

std::string deviceUID(AudioObjectID device) {
    CFStringRef uid = nullptr;
    AudioObjectPropertyAddress address = {
        kAudioDevicePropertyDeviceUID,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 size = sizeof(uid);
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &uid) != noErr) {
        return "";
    }
    std::string result = toStdString(uid);
    CFRelease(uid);
    return result;
}

bool isBuiltInInputDevice(AudioObjectID device) {
    UInt32 transport = 0;
    AudioObjectPropertyAddress address = {
        kAudioDevicePropertyTransportType,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 size = sizeof(transport);
    return AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &transport) == noErr &&
        transport == kAudioDeviceTransportTypeBuiltIn;
}

// True when the device can record. A speaker reports a zero-length stream
// configuration rather than an error, so the buffer list is inspected rather
// than trusted to be absent.
bool hasInputStreams(AudioObjectID device) {
    AudioObjectPropertyAddress address = {
        kAudioDevicePropertyStreamConfiguration,
        kAudioDevicePropertyScopeInput,
        kAudioObjectPropertyElementMain
    };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) != noErr ||
        size < sizeof(AudioBufferList)) {
        return false;
    }
    std::vector<unsigned char> buffer(size);
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, buffer.data()) != noErr) {
        return false;
    }
    return reinterpret_cast<AudioBufferList *>(buffer.data())->mNumberBuffers > 0;
}

AudioObjectID defaultInputDevice() {
    AudioObjectPropertyAddress address = {
        kAudioHardwarePropertyDefaultInputDevice,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, &device) != noErr) {
        return kAudioObjectUnknown;
    }
    return device;
}

}

std::vector<AudioInputDevice> listAudioInputDevices() {
    AudioObjectPropertyAddress address = {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr ||
        size == 0) {
        return {};
    }

    std::vector<AudioObjectID> devices(size / sizeof(AudioObjectID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size,
                                   devices.data()) != noErr) {
        return {};
    }

    const AudioObjectID default_device = defaultInputDevice();
    std::vector<AudioInputDevice> result;
    for (AudioObjectID device : devices) {
        // A device with no input streams cannot record, so it is not offered.
        if (!hasInputStreams(device)) continue;
        std::string name = deviceName(device);
        if (name.empty()) continue;
        result.push_back({deviceUID(device), name, device == default_device, isBuiltInInputDevice(device)});
    }
    return result;
}

std::string audioInputDeviceName(const std::string& id) {
    if (id.empty()) return "";
    for (const auto& device : listAudioInputDevices()) {
        if (device.id == id) return device.name;
    }
    return "";
}

#else

std::vector<AudioInputDevice> listAudioInputDevices() { return {}; }

std::string audioInputDeviceName(const std::string&) { return ""; }

#endif

// Outside Apple platforms there is nothing to resolve, so a saved id cannot be
// turned into a device name and the caller falls back to the system default.
std::string avfoundationInputSpec(const std::string& id) {
    if (id.empty()) return ":0";
    std::string name = audioInputDeviceName(id);
    // A device that has been unplugged must not break recording, so an
    // unresolvable id falls back to the system default rather than failing.
    return name.empty() ? ":0" : ":" + name;
}

}
