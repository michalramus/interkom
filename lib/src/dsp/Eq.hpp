#pragma once

#include "dsp/Biquad.hpp"

#include <array>

// Up to kMaxEqBands biquads in series; disabled bands are skipped.
class Eq {
  public:
    // Control thread. Publishes all bands at once; false if no parameter slot is free yet.
    bool setConfig(const EqConfig& config, std::uint32_t sampleRate);

    // RT thread. Filters in place through the enabled bands.
    void process(std::int32_t* samples, std::size_t count);

  private:
    struct Parameters {
        std::array<bool, kMaxEqBands> isBandEnabled{};
        std::array<BiquadCoefficients, kMaxEqBands> coefficients{};
    };

    ParameterPool<Parameters> parameters_;
    std::array<BiquadState, kMaxEqBands> states_{}; // RT only
};
