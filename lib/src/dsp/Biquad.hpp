#pragma once

#include "dsp/DspConfig.hpp"
#include "dsp/ParameterPool.hpp"

#include <cstddef>
#include <cstdint>

// Biquad coefficients normalised by a0, fixed point Q4.27.
struct BiquadCoefficients {
    std::int32_t b0 = 1 << 27;
    std::int32_t b1 = 0;
    std::int32_t b2 = 0;
    std::int32_t a1 = 0;
    std::int32_t a2 = 0;
};

// Direct form I history plus the rounding remainder fed into the next sample.
struct BiquadState {
    std::int32_t x1 = 0;
    std::int32_t x2 = 0;
    std::int32_t y1 = 0;
    std::int32_t y2 = 0;
    std::int64_t remainder = 0;
};

// RBJ cookbook design in double, rounded to Q4.27; a pass-through for non-finite or unusable values.
BiquadCoefficients computeBiquadCoefficients(const BiquadConfig& config, std::uint32_t sampleRate);

// Filters samples in place; samples and history are saturated to +-kBiquadLimit.
void filterBiquad(const BiquadCoefficients& coefficients, BiquadState& state, std::int32_t* samples,
                  std::size_t count);

// Keeps the history of a bypassed filter equal to its input.
void followBiquadBypass(BiquadState& state, const std::int32_t* samples, std::size_t count);

// One biquad stage.
class Biquad {
  public:
    // Control thread. False if no parameter slot is free yet.
    bool setConfig(const BiquadConfig& config, std::uint32_t sampleRate);

    // RT thread. Filters in place, or leaves the samples untouched when disabled.
    void process(std::int32_t* samples, std::size_t count);

  private:
    struct Parameters {
        bool enabled = false;
        BiquadCoefficients coefficients;
    };

    ParameterPool<Parameters> parameters_;
    BiquadState state_; // RT only
};
