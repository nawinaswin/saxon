#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace saxon {

// Wrap 16-bit mono PCM in a RIFF/WAVE container. The app plays these bytes
// directly, so no container is re-derived on playback.
std::vector<uint8_t> encodeWav(const std::vector<int16_t>& samples, int sample_rate);

// Standard base64 with padding, used to carry audio over the socket.
std::string base64Encode(const uint8_t* data, size_t length);
inline std::string base64Encode(const std::vector<uint8_t>& data) {
    return base64Encode(data.data(), data.size());
}

}
