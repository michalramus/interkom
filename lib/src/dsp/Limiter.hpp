#pragma once

#include "dsp/DspConfig.hpp"
#include "dsp/ParameterPool.hpp"

#include <cstddef>
#include <cstdint>

// Peak limiter: instant attack, one-pole release, no lookahead. Output never
// exceeds the ceiling (also clipped as a last resort).
class Limiter {
  public:
    // Control thread. False if no parameter slot is free yet.
    bool setConfig(const LimiterConfig& config, std::uint32_t sampleRate);

    // RT thread. Limits in place, or leaves the samples untouched when disabled.
    void process(std::int32_t* samples, std::size_t count);

  private:
    struct Parameters {
        bool enabled = false;
        std::int64_t ceilingLevel = 32767;    // in samples
        std::int32_t releaseCoefficient = 0;  // Q2.30 per-sample gain step
    };

    ParameterPool<Parameters> parameters_;
    std::int64_t gain_ = std::int64_t{1} << 30; // RT only: Q2.30, at most 1
};
