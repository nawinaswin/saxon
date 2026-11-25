#include "audio/audio_resampler.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace saxon;

namespace {

constexpr double kPi = 3.14159265358979323846;

// A steady tone, so resampling it changes its length but not its frequency. That
// separates a correct conversion from one that merely scales the sample count.
std::vector<int16_t> tone(double frequency, int rate, size_t frames, int amplitude = 12000) {
    std::vector<int16_t> samples;
    samples.reserve(frames);
    for (size_t index = 0; index < frames; ++index) {
        double value = amplitude * std::sin(2 * kPi * frequency * index / rate);
        samples.push_back(static_cast<int16_t>(std::lround(value)));
    }
    return samples;
}

// Goertzel magnitude at one frequency, which picks a single bin out of a signal
// far more cheaply than a full spectrum.
double magnitudeAt(const std::vector<int16_t>& samples, int rate, double frequency) {
    double coefficient = 2 * std::cos(2 * kPi * frequency / rate);
    double previous = 0;
    double previous_previous = 0;
    for (int16_t sample : samples) {
        double next = sample + coefficient * previous - previous_previous;
        previous_previous = previous;
        previous = next;
    }
    return std::hypot(previous - previous_previous * std::cos(2 * kPi * frequency / rate),
                      previous_previous * std::sin(2 * kPi * frequency / rate));
}

double dominantFrequency(const std::vector<int16_t>& samples, int rate) {
    // Search away from the bin's edges, where the Goertzel response is distorted.
    double best = 0;
    double best_magnitude = 0;
    for (int hz = 220; hz <= 3800; ++hz) {
        double magnitude = magnitudeAt(samples, rate, hz);
        if (magnitude > best_magnitude) {
            best_magnitude = magnitude;
            best = hz;
        }
    }
    return best;
}

double rootMeanSquare(const std::vector<int16_t>& samples) {
    if (samples.empty()) return 0;
    double total = 0;
    for (int16_t sample : samples) total += double(sample) * sample;
    return std::sqrt(total / samples.size());
}

} // namespace

int main() {
    // Halving the rate must halve the frame count.
    {
        auto input = tone(1000, 16000, 16000);
        std::string error;
        auto resampler = makeAudioResampler(16000, 8000, error);
        assert(resampler != nullptr);
        std::vector<int16_t> output;
        assert(resampler->resample(input.data(), input.size(), output, error));
        // A converter holding a small tail can overshoot the exact ratio slightly.
        double ratio = double(output.size()) / double(input.size());
        assert(ratio > 0.49 && ratio < 0.52);
        assert(rootMeanSquare(output) > 3000);
        assert(std::fabs(dominantFrequency(output, 8000) - 1000) < 30);
    }

    // Doubling the rate must double the frame count and keep the pitch.
    {
        auto input = tone(1000, 16000, 16000);
        std::string error;
        auto resampler = makeAudioResampler(16000, 32000, error);
        assert(resampler != nullptr);
        std::vector<int16_t> output;
        assert(resampler->resample(input.data(), input.size(), output, error));
        double ratio = double(output.size()) / double(input.size());
        assert(ratio > 1.96 && ratio < 2.04);
        assert(std::fabs(dominantFrequency(output, 32000) - 1000) < 30);
    }

    // A round trip returns to the original length, which is the property the
    // rate guard depends on when it restores real-time duration.
    {
        auto input = tone(440, 48000, 48000);
        std::string error;
        std::vector<int16_t> middle;
        auto down = makeAudioResampler(48000, 16000, error);
        assert(down != nullptr);
        assert(down->resample(input.data(), input.size(), middle, error));

        std::vector<int16_t> restored;
        auto up = makeAudioResampler(16000, 48000, error);
        assert(up != nullptr);
        assert(up->resample(middle.data(), middle.size(), restored, error));
        double ratio = double(restored.size()) / double(input.size());
        assert(ratio > 0.98 && ratio < 1.02);
    }

    // Feeding the converter in small pieces must match one large call, so a
    // capture split across callbacks does not drift or click.
    {
        auto input = tone(1000, 48000, 48000);
        std::string error;
        std::vector<int16_t> whole;
        auto single = makeAudioResampler(48000, 16000, error);
        assert(single != nullptr);
        assert(single->resample(input.data(), input.size(), whole, error));

        std::vector<int16_t> chunked;
        auto streaming = makeAudioResampler(48000, 16000, error);
        assert(streaming != nullptr);
        for (size_t offset = 0; offset < input.size(); offset += 997) {
            size_t count = std::min<size_t>(997, input.size() - offset);
            assert(streaming->resample(input.data() + offset, count, chunked, error));
        }
        double drift = std::fabs(double(chunked.size()) - double(whole.size())) / double(whole.size());
        assert(drift < 0.01);
    }

    // Converting to the same rate is not a conversion, so no converter exists.
    {
        std::string error;
        assert(makeAudioResampler(16000, 16000, error) == nullptr);
        assert(!error.empty());
    }

    // A zero rate is rejected rather than producing a division by zero.
    {
        std::string error;
        assert(makeAudioResampler(0, 16000, error) == nullptr);
        assert(!error.empty());
    }

    // An empty block is valid and produces nothing.
    {
        auto input = tone(1000, 48000, 48000);
        std::string error;
        auto resampler = makeAudioResampler(48000, 16000, error);
        assert(resampler != nullptr);
        std::vector<int16_t> output;
        assert(resampler->resample(input.data(), 0, output, error));
        assert(output.empty());
    }

    std::cout << "Audio resampler tests passed\n";
    return 0;
}
