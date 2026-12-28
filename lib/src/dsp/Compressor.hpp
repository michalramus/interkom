#pragma once

#include "dsp/DspConfig.hpp"
#include "dsp/ParameterPool.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

// Feed-forward compressor with a peak envelope (one-pole attack and release).
// The gain comes from a table indexed by the envelope, 32 steps per octave with
// linear interpolation, built on the control thread: no libm in process().
class Compressor {
  public:
    static constexpr std::size_t kGainTableSize = 25 * 32 + 1;

    // Control thread. False if no parameter slot is free yet.
    bool setConfig(const CompressorConfig& config, std::uint32_t sampleRate);

    // RT thread. Compresses in place, or leaves the samples untouched when disabled.
    void process(std::int32_t* samples, std::size_t count);

  private:
    struct Parameters {
        bool enabled = false;
        std::int32_t attackCoefficient = 0;  // Q2.30 per-sample envelope step
        std::int32_t releaseCoefficient = 0; // Q2.30
        std::array<std::int32_t, kGainTableSize> gainTable{}; // Q8.24 linear gain
    };

    ParameterPool<Parameters> parameters_;
    std::int64_t envelopeLevel_ = 0; // RT only: peak level in samples, Q.8
};
