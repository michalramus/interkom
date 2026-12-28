#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// Filter shapes from the RBJ audio EQ cookbook.
enum class BiquadType { highpass, lowpass, peaking, lowShelf, highShelf };

// One biquad filter; gainDb is used by peaking and shelves only.
struct BiquadConfig {
    bool enabled = false;
    BiquadType type = BiquadType::peaking;
    double frequencyHz = 1000;
    double gainDb = 0;
    double q = 1.0;
    bool operator==(const BiquadConfig& other) const = default;
};

// A Butterworth highpass or lowpass of the input chain.
struct FilterConfig {
    bool enabled = false;
    double frequencyHz = 1000;
    bool operator==(const FilterConfig& other) const = default;
};

inline constexpr std::size_t kMaxEqBands = 4;

// Bands of the equalizer, each its own biquad.
struct EqConfig {
    std::array<BiquadConfig, kMaxEqBands> bands{};
    bool operator==(const EqConfig& other) const = default;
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
    bool operator==(const CompressorConfig& other) const = default;
};

// Peak limiter with instant attack; ceiling in dBFS relative to int16 full scale.
struct LimiterConfig {
    bool enabled = false;
    double ceilingDb = -1;
    double releaseMs = 50;
    bool operator==(const LimiterConfig& other) const = default;
};

// Processing of one client's microphone: highpass, lowpass, eq, compressor, limiter.
struct InputDspConfig {
    FilterConfig highpass{false, 80};
    FilterConfig lowpass{false, 5000};
    EqConfig eq;
    CompressorConfig compressor;
    LimiterConfig limiter;
    bool operator==(const InputDspConfig& other) const = default;
};

// Processing of every output mix.
struct OutputDspConfig {
    LimiterConfig limiter{true, -1, 50};
    bool operator==(const OutputDspConfig& other) const = default;
};

struct DspConfig {
    InputDspConfig input;
    OutputDspConfig output;
    bool operator==(const DspConfig& other) const = default;
};

// The name of a filter shape as written in the config, and back; false if unknown.
const char* getBiquadTypeName(BiquadType type);
bool parseBiquadType(std::string_view name, BiquadType& type);

// A bad DSP value: field path as in the config (e.g. `eq.band.2.q`) and what is wrong.
struct DspIssue {
    std::string field;
    std::string message;
};

// The first bad value of any stage, or nothing; Nyquist is checked for enabled stages only.
std::optional<DspIssue> findDspIssue(const InputDspConfig& config, std::uint32_t sampleRate);
std::optional<DspIssue> findDspIssue(const OutputDspConfig& config);

// Enabled stages in one short line, e.g. `hp 80 Hz, comp -20 dB 3:1, lim -1 dB`, or `off`.
std::string describeDsp(const InputDspConfig& config);
std::string describeDsp(const OutputDspConfig& config);
