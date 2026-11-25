#include "audio/audio_resampler.h"

#include <algorithm>
#include <cmath>

#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#endif

namespace saxon {

namespace {

#ifndef __APPLE__

// Only the fallback converter interpolates by hand; the Core Audio converter
// does its own rounding.
int16_t clampToInt16(double value) {
    double rounded = std::nearbyint(value);
    if (rounded > 32767.0) return 32767;
    if (rounded < -32768.0) return -32768;
    return static_cast<int16_t>(rounded);
}

#endif

#ifdef __APPLE__

// A block of source audio the converter has not consumed yet, plus the cursor
// into it. AudioConverter pulls input through supplyInput, which describes where
// the caller's samples are for the duration of one fill.
struct SupplyState {
    size_t frames_total = 0;
    size_t frames_cursor = 0;
    bool interleaved = true;
    size_t bytes_per_frame = 0;
    size_t bytes_per_channel = 0;
    uint32_t channel_count = 1;
};

struct FillContext {
    const void* data = nullptr;
    size_t frames = 0;
    SupplyState state;
};

// Fills `io_data` with the frames the converter asked for. The buffer list is
// written in place, so the pointers it holds stay valid only for this call,
// which is exactly as long as the converter needs them.
OSStatus supplyInput(AudioConverterRef, UInt32* io_number_packets, AudioBufferList* io_data,
                     AudioStreamPacketDescription**, void* in_user_data) {
    FillContext* context = static_cast<FillContext*>(in_user_data);
    SupplyState* state = &context->state;
    if (*io_number_packets == 0) return noErr;
    if (state->frames_cursor >= state->frames_total) {
        // Reporting no more input with a success status makes the converter
        // flush the frames it is still holding. Reporting kAudioConverterErr_
        // InvalidInputSize here instead silently discards that tail, which
        // shortens the result by several percent and plays back too fast.
        *io_number_packets = 0;
        return noErr;
    }
    size_t available = state->frames_total - state->frames_cursor;
    size_t take = std::min(available, static_cast<size_t>(*io_number_packets));
    *io_number_packets = static_cast<UInt32>(take);

    const uint8_t* base = static_cast<const uint8_t*>(context->data);
    size_t from = state->frames_cursor;
    if (state->interleaved) {
        io_data->mNumberBuffers = 1;
        io_data->mBuffers[0].mNumberChannels = state->channel_count;
        io_data->mBuffers[0].mDataByteSize = static_cast<UInt32>(take * state->bytes_per_frame);
        io_data->mBuffers[0].mData = const_cast<uint8_t*>(base + from * state->bytes_per_frame);
    } else {
        io_data->mNumberBuffers = state->channel_count;
        for (uint32_t channel = 0; channel < state->channel_count; ++channel) {
            io_data->mBuffers[channel].mNumberChannels = 1;
            io_data->mBuffers[channel].mDataByteSize = static_cast<UInt32>(take * state->bytes_per_channel);
            io_data->mBuffers[channel].mData =
                const_cast<uint8_t*>(base + (from + channel * state->frames_total) * state->bytes_per_channel);
        }
    }
    state->frames_cursor += take;
    return noErr;
}

// Creates a converter and asks for the best rate conversion it will give.
AudioConverterRef makeConverter(const AudioStreamBasicDescription& from,
                                const AudioStreamBasicDescription& to) {
    AudioConverterRef converter = nullptr;
    if (AudioConverterNew(&from, &to, &converter) != noErr || converter == nullptr) {
        return nullptr;
    }
    UInt32 quality = kAudioConverterQuality_Max;
    AudioConverterSetProperty(converter, kAudioConverterSampleRateConverterQuality,
                              sizeof(quality), &quality);
    UInt32 complexity = kAudioConverterSampleRateConverterComplexity_Mastering;
    AudioConverterSetProperty(converter, kAudioConverterSampleRateConverterComplexity,
                              sizeof(complexity), &complexity);
    return converter;
}

// Runs a converter over `context.frames` samples and appends the result to
// `output`. Returns false with `error` set only on a real converter failure; a
// converter running out of input is the normal way a pass ends.
bool convert(AudioConverterRef converter, FillContext& context,
             std::vector<int16_t>& scratch, std::vector<int16_t>& output,
             std::string& error) {
    // The cursor spans the whole block: a pass ends either because the output
    // filled first or because the input ran out, and only the former repeats.
    context.state.frames_total = context.frames;
    context.state.frames_cursor = 0;

    for (int guard = 0; guard < 4096; ++guard) {
        AudioBufferList output_buffers = {};
        output_buffers.mNumberBuffers = 1;
        output_buffers.mBuffers[0].mNumberChannels = 1;
        output_buffers.mBuffers[0].mDataByteSize = static_cast<UInt32>(scratch.size() * sizeof(int16_t));
        output_buffers.mBuffers[0].mData = scratch.data();

        UInt32 capacity = static_cast<UInt32>(scratch.size());
        AudioStreamPacketDescription* packet_description = nullptr;
        OSStatus status = AudioConverterFillComplexBuffer(
            converter, supplyInput, &context, &capacity, &output_buffers, packet_description);

        if (capacity > 0) output.insert(output.end(), scratch.data(), scratch.data() + capacity);
        if (status != noErr && status != kAudioConverterErr_InvalidInputSize) {
            error = "Sample rate conversion failed with OSStatus " +
                    std::to_string(static_cast<long>(status));
            return false;
        }
        // Input exhausted. The converter can still hold a tail, so keep asking
        // until a pass writes nothing, then stop; asking again past that is free.
        if (context.state.frames_cursor >= context.frames && capacity == 0) break;
    }
    return true;
}

// AudioConverter at maximum rate-converter quality. Its interpolation state
// persists across calls, so feeding it successive capture blocks does not click
// at the seams.
class CoreAudioResampler : public AudioResampler {
public:
    CoreAudioResampler(int from_rate, int to_rate) {
        AudioStreamBasicDescription format = {};
        format.mSampleRate = from_rate;
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        format.mFramesPerPacket = 1;
        format.mChannelsPerFrame = 1;
        format.mBitsPerChannel = 16;
        format.mBytesPerPacket = 2;
        format.mBytesPerFrame = 2;

        AudioStreamBasicDescription target = format;
        target.mSampleRate = to_rate;

        converter_ = makeConverter(format, target);
        if (converter_ == nullptr) return;
        context_.state.channel_count = 1;
        context_.state.interleaved = true;
        context_.state.bytes_per_frame = sizeof(int16_t);
        context_.state.bytes_per_channel = sizeof(int16_t);
        // Headroom lets one input packet produce slightly more than one output
        // packet (512 frames at 48 kHz needs 172 frames at 16 kHz).
        scratch_.resize(static_cast<size_t>(from_rate / 8) + 1024);
    }

    ~CoreAudioResampler() override {
        if (converter_ != nullptr) AudioConverterDispose(converter_);
    }

    bool valid() const { return converter_ != nullptr; }

    bool resample(const int16_t* input, size_t frames,
                  std::vector<int16_t>& output, std::string& error) override {
        if (converter_ == nullptr) {
            error = "Sample rate converter is not initialised";
            return false;
        }
        if (frames == 0) return true;
        context_.data = input;
        context_.frames = frames;
        return convert(converter_, context_, scratch_, output, error);
    }

private:
    AudioConverterRef converter_ = nullptr;
    FillContext context_;
    std::vector<int16_t> scratch_;
};

#else

// Linear interpolation carrying a fractional read position across calls. Not a
// high-quality converter, but it holds duration and pitch correct on platforms
// with no system resampler. Never used for capture.
class LinearResampler : public AudioResampler {
public:
    LinearResampler(int from_rate, int to_rate)
        : step_(static_cast<double>(from_rate) / static_cast<double>(to_rate)) {}

    bool resample(const int16_t* input, size_t frames,
                  std::vector<int16_t>& output, std::string& error) override {
        (void)error;
        for (size_t index = 0; index < frames; ++index) {
            int16_t current = input[index];
            if (!have_previous_) {
                have_previous_ = true;
                previous_ = current;
                position_ = 1.0;
                output.push_back(current);
                continue;
            }
            while (position_ <= static_cast<double>(index)) {
                size_t low = static_cast<size_t>(position_) - 1;
                double fraction = position_ - static_cast<double>(low + 1);
                double a = static_cast<double>(previous_);
                double b = static_cast<double>(current);
                output.push_back(clampToInt16(a + (b - a) * fraction));
                position_ += step_;
            }
            previous_ = current;
        }
        return true;
    }

private:
    double step_ = 1.0;
    double position_ = 0.0;
    bool have_previous_ = false;
    int16_t previous_ = 0;
};

#endif

}

std::unique_ptr<AudioResampler> makeAudioResampler(int from_rate, int to_rate,
                                                    std::string& error) {
    if (from_rate <= 0 || to_rate <= 0) {
        error = "Invalid sample rate for resampling";
        return nullptr;
    }
    if (from_rate == to_rate) {
        error = "No resampling required";
        return nullptr;
    }
#ifdef __APPLE__
    auto converter = std::make_unique<CoreAudioResampler>(from_rate, to_rate);
    if (!converter->valid()) {
        error = "Could not create a Core Audio sample rate converter from " +
                std::to_string(from_rate) + " Hz to " + std::to_string(to_rate) + " Hz";
        return nullptr;
    }
    return converter;
#else
    return std::make_unique<LinearResampler>(from_rate, to_rate);
#endif
}

}
