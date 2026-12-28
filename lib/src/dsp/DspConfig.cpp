#include "dsp/DspConfig.hpp"

#include <sstream>
#include <utility>

namespace {

constexpr std::pair<BiquadType, const char*> kBiquadTypeNames[] = {
    {BiquadType::highpass, "highpass"}, {BiquadType::lowpass, "lowpass"},     {BiquadType::peaking, "peaking"},
    {BiquadType::lowShelf, "lowShelf"}, {BiquadType::highShelf, "highShelf"},
};

constexpr double kMinFrequencyHz = 10;

std::string formatNumber(double number) {
    std::ostringstream text;
    text << number;
    return text.str();
}

bool isInRange(double value, double low, double high) {
    return value >= low && value <= high;
}

// Checks one value against a closed range; the issue names the field and the range.
std::optional<DspIssue> checkRange(const std::string& field, double value, double low, double high) {
    if (isInRange(value, low, high)) {
        return std::nullopt;
    }
    return DspIssue{field, "must be " + formatNumber(low) + ".." + formatNumber(high)};
}

// A disabled stage may keep a frequency above Nyquist; it is only checked for the lower bound.
std::optional<DspIssue> checkFrequency(const std::string& field, double frequencyHz, std::uint32_t sampleRate,
                                       bool isEnabled) {
    const double nyquistHz = sampleRate / 2.0;
    if (frequencyHz >= kMinFrequencyHz && (!isEnabled || frequencyHz < nyquistHz)) {
        return std::nullopt;
    }
    return DspIssue{field, "must be >= " + formatNumber(kMinFrequencyHz) + " and below " + formatNumber(nyquistHz) +
                               " Hz (sampleRate / 2)"};
}

std::optional<DspIssue> findBandIssue(const std::string& prefix, const BiquadConfig& band, std::uint32_t sampleRate) {
    if (auto issue = checkFrequency(prefix + "frequencyHz", band.frequencyHz, sampleRate, band.enabled)) return issue;
    if (!(band.q > 0 && band.q <= 20)) return DspIssue{prefix + "q", "must be > 0 and <= 20"};
    return checkRange(prefix + "gainDb", band.gainDb, -15, 15);
}

std::optional<DspIssue> findLimiterIssue(const LimiterConfig& limiter) {
    if (auto issue = checkRange("limiter.ceilingDb", limiter.ceilingDb, -40, 0)) return issue;
    return checkRange("limiter.releaseMs", limiter.releaseMs, 1, 5000);
}

} // namespace

const char* getBiquadTypeName(BiquadType type) {
    for (const auto& [knownType, name] : kBiquadTypeNames) {
        if (knownType == type) {
            return name;
        }
    }
    return "";
}

bool parseBiquadType(std::string_view name, BiquadType& type) {
    for (const auto& [knownType, knownName] : kBiquadTypeNames) {
        if (name == knownName) {
            type = knownType;
            return true;
        }
    }
    return false;
}

std::optional<DspIssue> findDspIssue(const InputDspConfig& config, std::uint32_t sampleRate) {
    if (auto issue = checkFrequency("highpass.frequencyHz", config.highpass.frequencyHz, sampleRate,
                                    config.highpass.enabled)) {
        return issue;
    }
    if (auto issue = checkFrequency("lowpass.frequencyHz", config.lowpass.frequencyHz, sampleRate,
                                    config.lowpass.enabled)) {
        return issue;
    }
    for (std::size_t band = 0; band < kMaxEqBands; ++band) {
        const std::string prefix = "eq.band." + std::to_string(band + 1) + ".";
        if (auto issue = findBandIssue(prefix, config.eq.bands[band], sampleRate)) return issue;
    }
    const CompressorConfig& compressor = config.compressor;
    if (auto issue = checkRange("compressor.thresholdDb", compressor.thresholdDb, -60, 0)) return issue;
    if (auto issue = checkRange("compressor.ratio", compressor.ratio, 1, 20)) return issue;
    if (auto issue = checkRange("compressor.attackMs", compressor.attackMs, 0.1, 1000)) return issue;
    if (auto issue = checkRange("compressor.releaseMs", compressor.releaseMs, 1, 5000)) return issue;
    if (auto issue = checkRange("compressor.makeupDb", compressor.makeupDb, 0, 24)) return issue;
    if (auto issue = checkRange("compressor.kneeDb", compressor.kneeDb, 0, 24)) return issue;
    return findLimiterIssue(config.limiter);
}

std::optional<DspIssue> findDspIssue(const OutputDspConfig& config) {
    return findLimiterIssue(config.limiter);
}

std::string describeDsp(const InputDspConfig& config) {
    std::ostringstream text;
    const char* separator = "";
    const auto addStage = [&](const std::string& stageText) {
        text << separator << stageText;
        separator = ", ";
    };
    if (config.highpass.enabled) addStage("hp " + formatNumber(config.highpass.frequencyHz) + " Hz");
    if (config.lowpass.enabled) addStage("lp " + formatNumber(config.lowpass.frequencyHz) + " Hz");
    std::size_t enabledBands = 0;
    for (const BiquadConfig& band : config.eq.bands) {
        enabledBands += band.enabled ? 1 : 0;
    }
    if (enabledBands > 0) addStage("eq " + std::to_string(enabledBands) + (enabledBands == 1 ? " band" : " bands"));
    if (config.compressor.enabled) {
        addStage("comp " + formatNumber(config.compressor.thresholdDb) + " dB " +
                 formatNumber(config.compressor.ratio) + ":1");
    }
    if (config.limiter.enabled) addStage("lim " + formatNumber(config.limiter.ceilingDb) + " dB");
    const std::string description = text.str();
    return description.empty() ? "off" : description;
}

std::string describeDsp(const OutputDspConfig& config) {
    InputDspConfig limiterOnly;
    limiterOnly.limiter = config.limiter;
    return describeDsp(limiterOnly);
}
