#include "dsp/Compressor.hpp"

#include "dsp/Smoothing.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace {

constexpr int kStepsPerOctave = 32;
constexpr int kFirstOctave = 6; // envelope levels below 2^6 (Q.8) use the first entry
constexpr int kEnvelopeFractionBits = 8;
constexpr std::int64_t kDetectorLimit = (std::int64_t{1} << 23) - 1;
constexpr int kGainFractionBits = 24;
constexpr double kFullScale = 32767;
constexpr std::int64_t kUnitCoefficient = std::int64_t{1} << 30;

// Static curve with a soft knee, as the gain in dB at the given input level.
double computeGainDb(const CompressorConfig& config, double levelDb) {
    const double overDb = levelDb - config.thresholdDb;
    const double slope = 1 / config.ratio - 1;
    if (2 * overDb < -config.kneeDb) {
        return config.makeupDb;
    }
    if (2 * std::fabs(overDb) <= config.kneeDb) {
        const double kneeOverDb = overDb + config.kneeDb / 2;
        return config.makeupDb + slope * kneeOverDb * kneeOverDb / (2 * config.kneeDb);
    }
    return config.makeupDb + slope * overDb;
}

bool isFiniteConfig(const CompressorConfig& config) {
    return std::isfinite(config.thresholdDb) && std::isfinite(config.ratio) && std::isfinite(config.attackMs) &&
           std::isfinite(config.releaseMs) && std::isfinite(config.makeupDb) && std::isfinite(config.kneeDb);
}

// Envelope level (Q.8) at which a table entry sits.
double getTableEntryLevel(std::size_t index) {
    const int octave = kFirstOctave + static_cast<int>(index) / kStepsPerOctave;
    const double step = static_cast<double>(index % kStepsPerOctave) / kStepsPerOctave;
    return std::ldexp(1 + step, octave);
}

std::int32_t lookupGain(const std::array<std::int32_t, Compressor::kGainTableSize>& gainTable,
                        std::uint32_t envelopeLevel) {
    if (envelopeLevel < (1u << kFirstOctave)) {
        return gainTable[0];
    }
    const int octave = std::bit_width(envelopeLevel) - 1;
    const std::uint32_t offset = envelopeLevel - (1u << octave);
    // Position inside the octave on 13 bits: 5 for the step, 8 for the interpolation.
    const std::uint32_t position = octave >= 13 ? offset >> (octave - 13) : offset << (13 - octave);
    const std::size_t index = static_cast<std::size_t>(octave - kFirstOctave) * kStepsPerOctave + (position >> 8);
    const std::int64_t difference = std::int64_t{gainTable[index + 1]} - gainTable[index];
    return static_cast<std::int32_t>(gainTable[index] + ((difference * (position & 255)) >> 8));
}

} // namespace

bool Compressor::setConfig(const CompressorConfig& config, std::uint32_t sampleRate) {
    Parameters nextParameters;
    nextParameters.enabled = config.enabled;
    if (!isFiniteConfig(config)) {
        nextParameters.enabled = false;
        return parameters_.publish(nextParameters);
    }
    nextParameters.attackCoefficient = computeSmoothingCoefficient(config.attackMs, sampleRate);
    nextParameters.releaseCoefficient = computeSmoothingCoefficient(config.releaseMs, sampleRate);
    for (std::size_t index = 0; index < kGainTableSize; ++index) {
        const double levelDb = 20 * std::log10(getTableEntryLevel(index) / (1 << kEnvelopeFractionBits) / kFullScale);
        const double gain = std::pow(10.0, computeGainDb(config, levelDb) / 20);
        const double scaledGain = std::ldexp(gain, kGainFractionBits);
        if (!std::isfinite(scaledGain) || scaledGain > 2147483647.0) {
            nextParameters.enabled = false;
            return parameters_.publish(nextParameters);
        }
        nextParameters.gainTable[index] = static_cast<std::int32_t>(std::llround(scaledGain));
    }
    return parameters_.publish(nextParameters);
}

void Compressor::process(std::int32_t* samples, std::size_t count) {
    const Parameters& parameters = parameters_.acquire();
    if (!parameters.enabled) {
        return;
    }
    for (std::size_t index = 0; index < count; ++index) {
        const std::int64_t sample = samples[index];
        const std::int64_t detectorLevel = std::min(std::abs(sample), kDetectorLimit) << kEnvelopeFractionBits;
        const std::int64_t coefficient =
            detectorLevel > envelopeLevel_ ? parameters.attackCoefficient : parameters.releaseCoefficient;
        const std::int64_t scaledStep = (detectorLevel - envelopeLevel_) * coefficient;
        // Rounded toward the detector so the envelope always reaches it.
        envelopeLevel_ += scaledStep > 0 ? (scaledStep + kUnitCoefficient - 1) >> 30 : scaledStep >> 30;
        const std::int64_t gain = lookupGain(parameters.gainTable, static_cast<std::uint32_t>(envelopeLevel_));
        const std::int64_t output = (sample * gain + (std::int64_t{1} << (kGainFractionBits - 1))) >> kGainFractionBits;
        samples[index] = static_cast<std::int32_t>(std::clamp<std::int64_t>(
            output, std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max()));
    }
}
