#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// Filter shapes from the RBJ audio EQ cookbook.
enum class BiquadType { highpass, lowpass, peaking, lowShelf, highShelf };

// One biquad filter; gainDb is used by peaking and shelves only.
struct BiquadConfig {
    bool enabled = false;
    BiquadType type = BiquadType::peaking;
    double frequencyHz = 1000;
    double gainDb = 0;
    double q = 1.0;
};

// A Butterworth highpass or lowpass of the input chain.
struct FilterConfig {
    bool enabled = false;
    double frequencyHz = 1000;
};

inline constexpr std::size_t kMaxEqBands = 4;

// Bands of the equalizer, each its own biquad.
struct EqConfig {
    std::array<BiquadConfig, kMaxEqBands> bands{};
};

// Feed-forward compressor; levels in dBFS relative to int16 full scale.
struct CompressorConfig {
    bool enabled = false;
    double thresholdDb = -20;
    double ratio = 3;
    double attackMs = 5;
    double releaseMs = 100;
    double makeupDb = 0;
    double kneeDb = 0;
};

// Peak limiter with instant attack; ceiling in dBFS relative to int16 full scale.
struct LimiterConfig {
    bool enabled = false;
    double ceilingDb = -1;
    double releaseMs = 50;
};

// Processing of one client's microphone: highpass, lowpass, eq, compressor, limiter.
struct InputDspConfig {
    FilterConfig highpass{false, 80};
    FilterConfig lowpass{false, 5000};
    EqConfig eq;
    CompressorConfig compressor;
    LimiterConfig limiter;
};

// Processing of every output mix.
struct OutputDspConfig {
    LimiterConfig limiter{true, -1, 50};
};

struct DspConfig {
    InputDspConfig input;
    OutputDspConfig output;
};
