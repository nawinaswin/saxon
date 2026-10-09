#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace saxon {

// Converts mono signed 16-bit PCM between sample rates while preserving
// duration, so a recording plays back at the speed it was spoken.
//
// On Apple platforms this wraps AudioConverter at maximum sample-rate-converter
// quality. Elsewhere a linear interpolator stands in, which is adequate for the
// debug-only rate guard but is not used for normal capture.
class AudioResampler {
public:
    virtual ~AudioResampler() = default;

    // Resamples `frames` samples from `from_rate` to `to_rate` and appends the
    // result to `output`. Conversions are continuous across calls, so the caller
    // may feed arbitrary block sizes without clicks at the seams.
    //
    // Returns false and fills `error` only when the platform converter could not
    // be created; a converter created successfully never fails afterwards.
    virtual bool resample(const int16_t* input, size_t frames,
                          std::vector<int16_t>& output, std::string& error) = 0;
};

// Creates a streaming converter between two sample rates. Returns nullptr and
// fills `error` when the rates are equal (no conversion is needed) or when the
// platform converter cannot be created.
std::unique_ptr<AudioResampler> makeAudioResampler(int from_rate, int to_rate,
                                                    std::string& error);

}

