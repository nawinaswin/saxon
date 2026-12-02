#include "audio/coreaudio_capture.h"
#include "audio/microphone_permission.h"

#ifdef __APPLE__

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace saxon {

namespace {

bool debugEnabled() {
    static const bool enabled = std::getenv("SAXON_AUDIO_DEBUG") != nullptr;
    return enabled;
}

// Resolves a saved CoreAudio device UID to a device. An empty UID follows the
// system default, which is what the daemon has always used and which keeps
// working when headphones appear.
AudioDeviceID resolveDevice(const std::string& uid) {
    if (uid.empty()) {
        AudioObjectPropertyAddress address = {
            kAudioHardwarePropertyDefaultInputDevice,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        AudioDeviceID device = kAudioObjectUnknown;
        UInt32 size = sizeof(device);
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, &device) != noErr) {
            return kAudioObjectUnknown;
        }
        return device;
    }

    AudioObjectPropertyAddress address = {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    AudioObjectID devices[128] = {};
    UInt32 size = sizeof(devices);
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr) {
        return kAudioObjectUnknown;
    }
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, devices);
    for (UInt32 index = 0; index < size / sizeof(AudioObjectID); ++index) {
        CFStringRef device_uid = nullptr;
        UInt32 uid_size = sizeof(device_uid);
        AudioObjectPropertyAddress uid_address = {
            kAudioDevicePropertyDeviceUID,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        if (AudioObjectGetPropertyData(devices[index], &uid_address, 0, nullptr, &uid_size, &device_uid) != noErr ||
            device_uid == nullptr) {
            continue;
        }
        char buffer[512] = {0};
        bool matched = CFStringGetCString(device_uid, buffer, sizeof(buffer), kCFStringEncodingUTF8) != 0 &&
                       uid == buffer;
        CFRelease(device_uid);
        if (matched) return devices[index];
    }
    return kAudioObjectUnknown;
}

// A block of hardware audio waiting to be converted, plus the cursor into it.
struct SupplyState {
    size_t frames_total = 0;
    size_t frames_cursor = 0;
    bool interleaved = true;
    size_t bytes_per_frame = 0;
    size_t bytes_per_channel = 0;
    uint32_t channel_count = 1;
};

struct FillContext {
    const AudioBufferList* hardware = nullptr;
    SupplyState state;
};

// Describes where the hardware's frames starting at `from` live. The list is
// filled in place, so its pointers stay valid only for the duration of the fill,
// which is exactly as long as the converter needs them.
OSStatus supplyInput(AudioConverterRef, UInt32* io_number_packets, AudioBufferList* io_data,
                     AudioStreamPacketDescription**, void* in_user_data) {
    FillContext* context = static_cast<FillContext*>(in_user_data);
    SupplyState* state = &context->state;
    if (*io_number_packets == 0) return noErr;
    if (state->frames_cursor >= state->frames_total) {
        // Reporting no more input with a success status makes the converter
        // flush the frames it is still holding. Reporting kAudioConverterErr_
        // InvalidInputSize instead silently discards that tail, which shortens
        // every callback by several percent and drifts the recording fast.
        *io_number_packets = 0;
        return noErr;
    }
    size_t available = state->frames_total - state->frames_cursor;
    size_t take = std::min(available, static_cast<size_t>(*io_number_packets));
    *io_number_packets = static_cast<UInt32>(take);
    size_t from = state->frames_cursor;

    if (state->interleaved) {
        io_data->mNumberBuffers = 1;
        io_data->mBuffers[0].mNumberChannels = state->channel_count;
        io_data->mBuffers[0].mDataByteSize = static_cast<UInt32>(take * state->bytes_per_frame);
        io_data->mBuffers[0].mData = static_cast<uint8_t*>(context->hardware->mBuffers[0].mData) +
                                     from * state->bytes_per_frame;
    } else {
        io_data->mNumberBuffers = state->channel_count;
        for (uint32_t channel = 0; channel < state->channel_count; ++channel) {
            io_data->mBuffers[channel].mNumberChannels = 1;
            io_data->mBuffers[channel].mDataByteSize = static_cast<UInt32>(take * state->bytes_per_channel);
            io_data->mBuffers[channel].mData = static_cast<uint8_t*>(context->hardware->mBuffers[channel].mData) +
                                               from * state->bytes_per_channel;
        }
    }
    state->frames_cursor += take;
    return noErr;
}

// Microphone capture straight off the Core Audio HAL.
//
// This deliberately does not use an AudioUnit. On macOS 26 and later the HAL
// output unit's input callback is invoked with a null buffer list, so it silently
// yields no audio, and AudioUnitRender rejects a pull from the input bus. Driving
// the device's own IOProc instead is both the supported path and the accurate
// one: it delivers a real frame count per callback, which is what makes a
// recording last as long as it was spoken. FFmpeg's avfoundation demuxer on the
// same devices delivers only about 83% of the audio its own clock accounts for,
// which is why recordings made through it play back roughly 20% too fast.
class CoreAudioCapture : public CaptureBackend {
public:
    ~CoreAudioCapture() override { stop(); }

    bool start(const AudioCaptureConfig& config, const CaptureSampleSink& sink) override {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        stopLocked();

        target_rate_ = config.sample_rate;
        sink_ = sink;
        setError("");

        std::string permission_error;
        if (!ensureMicrophoneAccess(permission_error)) {
            setError(permission_error);
            sink_ = nullptr;
            return false;
        }

        device_ = resolveDevice(config.input_device_uid);
        if (device_ == kAudioObjectUnknown) {
            setError(config.input_device_uid.empty()
                         ? "No default audio input device is available"
                         : "Microphone '" + config.input_device_uid + "' is not connected");
            sink_ = nullptr;
            return false;
        }

        if (!readDeviceFormat()) {
            sink_ = nullptr;
            return false;
        }
        if (!createConverter()) {
            sink_ = nullptr;
            return false;
        }

        OSStatus status = AudioDeviceCreateIOProcID(device_, &CoreAudioCapture::ioProcTrunk, this,
                                                    &io_proc_);
        if (status != noErr || io_proc_ == nullptr) {
            io_proc_ = nullptr;
            setError("Could not attach an input callback to the microphone: OSStatus " +
                     std::to_string(static_cast<long>(status)));
            sink_ = nullptr;
            return false;
        }

        running_ = true;
        status = AudioDeviceStart(device_, io_proc_);
        if (status != noErr) {
            running_ = false;
            AudioDeviceDestroyIOProcID(device_, io_proc_);
            io_proc_ = nullptr;
            setError("Could not start microphone capture: OSStatus " +
                     std::to_string(static_cast<long>(status)));
            sink_ = nullptr;
            return false;
        }
        return true;
    }

    void stop() override {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        stopLocked();
    }

    void setSampleProcessingEnabled(bool enabled) override {
        process_samples_.store(enabled);
    }

    bool isRunning() const override { return running_.load(); }

    std::chrono::steady_clock::time_point lastInputCallbackAt() const override {
        const int64_t nanos = last_input_callback_ns_.load();
        if (nanos <= 0) return {};
        return std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::nanoseconds(nanos)));
    }

    std::string lastError() const override {
        std::lock_guard<std::mutex> lock(error_mutex_);
        return error_;
    }

private:
    void setError(const std::string& message) {
        std::lock_guard<std::mutex> lock(error_mutex_);
        error_ = message;
    }

    // Reads the microphone's native capture format and derives the frame
    // geometry from it. HALs are inconsistent about mBytesPerFrame, sometimes
    // reporting zero, so the geometry comes from the sample width and channel
    // count instead; a wrong value here would make the converter read past the
    // end of every block.
    bool readDeviceFormat() {
        AudioObjectPropertyAddress format_address = {
            kAudioDevicePropertyStreamFormat,
            kAudioObjectPropertyScopeInput,
            kAudioObjectPropertyElementMain
        };
        UInt32 size = sizeof(input_format_);
        if (AudioObjectGetPropertyData(device_, &format_address, 0, nullptr, &size, &input_format_) != noErr) {
            setError("Could not read the microphone's audio format");
            return false;
        }
        if (input_format_.mSampleRate == 0 || input_format_.mChannelsPerFrame == 0) {
            setError("The microphone reported an empty audio format");
            return false;
        }

        input_rate_ = static_cast<int>(input_format_.mSampleRate);
        interleaved_ = (input_format_.mFormatFlags & kAudioFormatFlagIsNonInterleaved) == 0;
        channel_count_ = input_format_.mChannelsPerFrame;
        is_float_ = (input_format_.mFormatFlags & kAudioFormatFlagIsFloat) != 0;

        uint32_t bytes_per_sample = input_format_.mBitsPerChannel / 8;
        if (bytes_per_sample == 0) {
            if (is_float_) bytes_per_sample = sizeof(float);
            else if (input_format_.mFormatFlags & kAudioFormatFlagIsSignedInteger) bytes_per_sample = sizeof(int16_t);
        }
        bool valid = input_format_.mFormatID == kAudioFormatLinearPCM && bytes_per_sample != 0 &&
                     (is_float_ ? bytes_per_sample == sizeof(float) : bytes_per_sample == sizeof(int16_t));
        if (!valid) {
            setError("The microphone delivers a format this backend cannot convert");
            return false;
        }

        if (interleaved_) {
            bytes_per_frame_ = bytes_per_sample * channel_count_;
            bytes_per_channel_ = bytes_per_sample;
        } else {
            bytes_per_frame_ = bytes_per_sample;
            bytes_per_channel_ = bytes_per_sample;
        }
        // The converter is pointed at the format we just normalised.
        input_format_.mBitsPerChannel = bytes_per_sample * 8;
        input_format_.mBytesPerFrame = static_cast<UInt32>(bytes_per_frame_);
        input_format_.mBytesPerPacket = static_cast<UInt32>(bytes_per_frame_);
        input_format_.mChannelsPerFrame = channel_count_;

        AudioObjectPropertyAddress buffer_address = {
            kAudioDevicePropertyBufferFrameSize,
            kAudioObjectPropertyScopeInput,
            kAudioObjectPropertyElementMain
        };
        UInt32 frames_per_buffer = 0;
        UInt32 buffer_size = sizeof(frames_per_buffer);
        if (AudioObjectGetPropertyData(device_, &buffer_address, 0, nullptr, &buffer_size, &frames_per_buffer) != noErr) {
            frames_per_buffer = 0;
        }
        frames_per_buffer_ = frames_per_buffer ? frames_per_buffer : 4096;

        if (debugEnabled()) {
            fprintf(stderr,
                    "[saxon] microphone: %.0f Hz, %u ch, %u bits, flags 0x%x (interleaved=%d), "
                    "%u frames/callback\n",
                    input_format_.mSampleRate, channel_count_, input_format_.mBitsPerChannel,
                    input_format_.mFormatFlags, interleaved_ ? 1 : 0, frames_per_buffer_);
        }
        return true;
    }

    bool createConverter() {
        output_format_ = input_format_;
        output_format_.mSampleRate = target_rate_;
        output_format_.mFormatID = kAudioFormatLinearPCM;
        output_format_.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        output_format_.mChannelsPerFrame = 1;
        output_format_.mBitsPerChannel = 16;
        output_format_.mBytesPerFrame = 2;
        output_format_.mBytesPerPacket = 2;
        output_format_.mFramesPerPacket = 1;

        OSStatus status = AudioConverterNew(&input_format_, &output_format_, &converter_);
        if (status != noErr || converter_ == nullptr) {
            converter_ = nullptr;
            setError("Could not create the microphone sample rate converter: OSStatus " +
                     std::to_string(static_cast<long>(status)));
            return false;
        }
        // High quality is ample for speech. Mastering quality can make the
        // realtime device callback do needless work and increases the chance
        // of missing a hardware deadline on slower machines.
        UInt32 quality = kAudioConverterQuality_High;
        AudioConverterSetProperty(converter_, kAudioConverterSampleRateConverterQuality,
                                  sizeof(quality), &quality);
        UInt32 complexity = kAudioConverterSampleRateConverterComplexity_Normal;
        AudioConverterSetProperty(converter_, kAudioConverterSampleRateConverterComplexity,
                                  sizeof(complexity), &complexity);

        // Worst case for one full callback, with slack for converter latency.
        output_.resize(static_cast<size_t>(frames_per_buffer_) * 2 +
                       static_cast<size_t>(target_rate_) / 8 + 1024);
        fill_.state.channel_count = channel_count_;
        fill_.state.interleaved = interleaved_;
        fill_.state.bytes_per_frame = bytes_per_frame_;
        fill_.state.bytes_per_channel = bytes_per_channel_;
        return true;
    }

    void stopLocked() {
        // AudioDeviceStop waits for an in-flight callback to return, so the sink
        // is only dropped once no callback can still be holding it.
        if (running_.load()) {
            running_ = false;
            if (device_ != kAudioObjectUnknown && io_proc_ != nullptr) {
                AudioDeviceStop(device_, io_proc_);
            }
        }
        sink_ = nullptr;
        if (device_ != kAudioObjectUnknown && io_proc_ != nullptr) {
            AudioDeviceDestroyIOProcID(device_, io_proc_);
            io_proc_ = nullptr;
        }
        if (converter_ != nullptr) {
            AudioConverterDispose(converter_);
            converter_ = nullptr;
        }
    }

    static OSStatus ioProcTrunk(AudioObjectID device, const AudioTimeStamp* now,
                                const AudioBufferList* input_data,
                                const AudioTimeStamp* input_time, AudioBufferList* output_data,
                                const AudioTimeStamp* output_time, void* client_data) {
        (void)device;
        (void)now;
        (void)output_time;
        (void)output_data;
        return static_cast<CoreAudioCapture*>(client_data)->handleInput(input_time, input_data);
    }

    OSStatus handleInput(const AudioTimeStamp* input_time, const AudioBufferList* buffers) {
        if (!running_.load()) return noErr;
        const auto callback_at = std::chrono::steady_clock::now().time_since_epoch();
        last_input_callback_ns_.store(std::chrono::duration_cast<std::chrono::nanoseconds>(callback_at).count());
        if (buffers == nullptr) return noErr;
        // Warm mode keeps a small pre-roll window so the samples immediately
        // after a key press can be preserved.
        if (!process_samples_.load()) return noErr;
        CaptureSampleSink sink = sink_;
        if (!sink || converter_ == nullptr) return noErr;

        uint64_t first_frame_time_ns = 0;
        bool estimated_input_time = false;
        if (input_time && (input_time->mFlags & kAudioTimeStampHostTimeValid)) {
            first_frame_time_ns = AudioConvertHostTimeToNanos(input_time->mHostTime);
        } else {
            // Preserve a usable time base on devices that omit input host time.
            first_frame_time_ns = AudioConvertHostTimeToNanos(AudioGetCurrentHostTime());
            estimated_input_time = true;
        }

        size_t frames = 0;
        if (interleaved_) {
            if (buffers->mNumberBuffers < 1) return noErr;
            frames = buffers->mBuffers[0].mDataByteSize / std::max<size_t>(bytes_per_frame_, 1);
        } else {
            uint32_t channels = std::min<uint32_t>(buffers->mNumberBuffers, channel_count_);
            for (uint32_t index = 0; index < channels; ++index) {
                frames = std::max(frames, buffers->mBuffers[index].mDataByteSize /
                                                 std::max<size_t>(bytes_per_channel_, 1));
            }
        }
        if (frames == 0) return noErr;

        if (estimated_input_time && input_rate_ > 0) {
            const uint64_t packet_duration_ns = static_cast<uint64_t>(frames) * 1'000'000'000ULL /
                static_cast<uint64_t>(input_rate_);
            first_frame_time_ns = first_frame_time_ns > packet_duration_ns
                ? first_frame_time_ns - packet_duration_ns : 0;
        }

        fill_.hardware = buffers;
        fill_.state.frames_total = frames;
        fill_.state.frames_cursor = 0;

        // The input is exhausted, but the converter can still hold a tail, so a
        // few extra passes are allowed to drain it.
        size_t emitted_samples = 0;
        for (int guard = 0; guard < 36; ++guard) {
            AudioBufferList output_buffers = {};
            output_buffers.mNumberBuffers = 1;
            output_buffers.mBuffers[0].mNumberChannels = 1;
            output_buffers.mBuffers[0].mDataByteSize = static_cast<UInt32>(output_.size() * sizeof(int16_t));
            output_buffers.mBuffers[0].mData = output_.data();

            UInt32 capacity = static_cast<UInt32>(output_.size());
            AudioStreamPacketDescription* packet_description = nullptr;
            OSStatus status = AudioConverterFillComplexBuffer(
                converter_, supplyInput, &fill_, &capacity, &output_buffers, packet_description);
            if (capacity > 0) {
                const uint64_t output_offset_ns = static_cast<uint64_t>(emitted_samples) * 1'000'000'000ULL /
                    static_cast<uint64_t>(std::max(target_rate_, 1));
                sink(reinterpret_cast<const int16_t*>(output_.data()), capacity,
                     first_frame_time_ns + output_offset_ns);
                emitted_samples += capacity;
            }
            if (status != noErr && status != kAudioConverterErr_InvalidInputSize) {
                setError("Microphone sample rate conversion failed: OSStatus " +
                         std::to_string(static_cast<long>(status)));
                return status;
            }
            if (fill_.state.frames_cursor >= fill_.state.frames_total && capacity == 0) break;
        }
        return noErr;
    }

    mutable std::mutex lifecycle_mutex_;
    mutable std::mutex error_mutex_;

    AudioDeviceID device_ = kAudioObjectUnknown;
    AudioDeviceIOProcID io_proc_ = nullptr;
    AudioConverterRef converter_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> process_samples_{true};
    std::atomic<int64_t> last_input_callback_ns_{0};

    AudioStreamBasicDescription input_format_ = {};
    AudioStreamBasicDescription output_format_ = {};
    int input_rate_ = 0;
    int target_rate_ = 16000;
    bool interleaved_ = true;
    bool is_float_ = false;
    uint32_t channel_count_ = 1;
    uint32_t frames_per_buffer_ = 4096;
    size_t bytes_per_frame_ = 0;
    size_t bytes_per_channel_ = 0;

    std::vector<int16_t> output_;
    FillContext fill_;
    CaptureSampleSink sink_;
    std::string error_;
};

}

std::unique_ptr<CaptureBackend> makeCoreAudioCapture() {
    return std::make_unique<CoreAudioCapture>();
}

}

#else

namespace saxon {

std::unique_ptr<CaptureBackend> makeCoreAudioCapture() { return nullptr; }

}

#endif
