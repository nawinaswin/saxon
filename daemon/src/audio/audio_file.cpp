#include "audio/audio_file.h"
#include <cstring>

namespace saxon {

namespace {

constexpr int WAV_CHANNELS = 1;
constexpr int WAV_BITS_PER_SAMPLE = 16;
constexpr size_t WAV_HEADER_SIZE = 44;

void writeLe32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
}

void writeLe16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

void writeTag(std::vector<uint8_t>& out, const char* tag) {
    out.insert(out.end(), tag, tag + 4);
}

} // namespace

std::vector<uint8_t> encodeWav(const std::vector<int16_t>& samples, int sample_rate) {
    const uint32_t data_size = static_cast<uint32_t>(samples.size() * sizeof(int16_t));
    const uint32_t byte_rate = static_cast<uint32_t>(sample_rate) * WAV_CHANNELS * (WAV_BITS_PER_SAMPLE / 8);
    const uint16_t block_align = WAV_CHANNELS * (WAV_BITS_PER_SAMPLE / 8);

    std::vector<uint8_t> wav;
    wav.reserve(WAV_HEADER_SIZE + data_size);

    writeTag(wav, "RIFF");
    writeLe32(wav, 36 + data_size);
    writeTag(wav, "WAVE");

    writeTag(wav, "fmt ");
    writeLe32(wav, 16);                                 // PCM fmt chunk size
    writeLe16(wav, 1);                                  // PCM
    writeLe16(wav, WAV_CHANNELS);
    writeLe32(wav, static_cast<uint32_t>(sample_rate));
    writeLe32(wav, byte_rate);
    writeLe16(wav, block_align);
    writeLe16(wav, WAV_BITS_PER_SAMPLE);

    writeTag(wav, "data");
    writeLe32(wav, data_size);

    // Samples are already little-endian, which is what the format stores.
    const auto* bytes = reinterpret_cast<const uint8_t*>(samples.data());
    wav.insert(wav.end(), bytes, bytes + data_size);

    return wav;
}

std::string base64Encode(const uint8_t* data, size_t length) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string out;
    out.reserve(((length + 2) / 3) * 4);

    size_t i = 0;
    for (; i + 3 <= length; i += 3) {
        uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                          (static_cast<uint32_t>(data[i + 1]) << 8) |
                          static_cast<uint32_t>(data[i + 2]);
        out += alphabet[(triple >> 18) & 0x3F];
        out += alphabet[(triple >> 12) & 0x3F];
        out += alphabet[(triple >> 6) & 0x3F];
        out += alphabet[triple & 0x3F];
    }

    if (i < length) {
        const size_t remaining = length - i;
        uint32_t triple = static_cast<uint32_t>(data[i]) << 16;
        if (remaining == 2) {
            triple |= static_cast<uint32_t>(data[i + 1]) << 8;
        }
        out += alphabet[(triple >> 18) & 0x3F];
        out += alphabet[(triple >> 12) & 0x3F];
        out += remaining == 2 ? alphabet[(triple >> 6) & 0x3F] : '=';
        out += '=';
    }

    return out;
}

}
