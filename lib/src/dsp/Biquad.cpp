#include "dsp/Biquad.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace {

constexpr int kFractionBits = 27;
constexpr std::int64_t kBiquadLimit = std::int64_t{1} << 27;
constexpr double kPi = 3.14159265358979323846;

std::int32_t convertToFixed(double coefficient) {
    assert(std::isfinite(coefficient));
    const double scaledCoefficient = std::round(coefficient * static_cast<double>(std::int64_t{1} << kFractionBits));
    return static_cast<std::int32_t>(std::clamp(scaledCoefficient, -2147483647.0, 2147483647.0));
}

std::int32_t saturateSample(std::int64_t sample) {
    return static_cast<std::int32_t>(std::clamp(sample, -kBiquadLimit, kBiquadLimit));
}

} // namespace

BiquadCoefficients computeBiquadCoefficients(const BiquadConfig& config, std::uint32_t sampleRate) {
    if (sampleRate == 0 || !std::isfinite(config.frequencyHz) || !std::isfinite(config.gainDb) ||
        !std::isfinite(config.q) || config.q <= 0) {
        return {};
    }
    const double omega = 2 * kPi * config.frequencyHz / sampleRate;
    const double cosOmega = std::cos(omega);
    const double alpha = std::sin(omega) / (2 * config.q);
    const double amplitude = std::pow(10.0, config.gainDb / 40);
    const double shelfTerm = 2 * std::sqrt(amplitude) * alpha;
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
    switch (config.type) {
    case BiquadType::highpass:
        b0 = (1 + cosOmega) / 2, b1 = -(1 + cosOmega), b2 = (1 + cosOmega) / 2;
        a0 = 1 + alpha, a1 = -2 * cosOmega, a2 = 1 - alpha;
        break;
    case BiquadType::lowpass:
        b0 = (1 - cosOmega) / 2, b1 = 1 - cosOmega, b2 = (1 - cosOmega) / 2;
        a0 = 1 + alpha, a1 = -2 * cosOmega, a2 = 1 - alpha;
        break;
    case BiquadType::peaking:
        b0 = 1 + alpha * amplitude, b1 = -2 * cosOmega, b2 = 1 - alpha * amplitude;
        a0 = 1 + alpha / amplitude, a1 = -2 * cosOmega, a2 = 1 - alpha / amplitude;
        break;
    case BiquadType::lowShelf:
        b0 = amplitude * ((amplitude + 1) - (amplitude - 1) * cosOmega + shelfTerm);
        b1 = 2 * amplitude * ((amplitude - 1) - (amplitude + 1) * cosOmega);
        b2 = amplitude * ((amplitude + 1) - (amplitude - 1) * cosOmega - shelfTerm);
        a0 = (amplitude + 1) + (amplitude - 1) * cosOmega + shelfTerm;
        a1 = -2 * ((amplitude - 1) + (amplitude + 1) * cosOmega);
        a2 = (amplitude + 1) + (amplitude - 1) * cosOmega - shelfTerm;
        break;
    case BiquadType::highShelf:
        b0 = amplitude * ((amplitude + 1) + (amplitude - 1) * cosOmega + shelfTerm);
        b1 = -2 * amplitude * ((amplitude - 1) + (amplitude + 1) * cosOmega);
        b2 = amplitude * ((amplitude + 1) + (amplitude - 1) * cosOmega - shelfTerm);
        a0 = (amplitude + 1) - (amplitude - 1) * cosOmega + shelfTerm;
        a1 = 2 * ((amplitude - 1) - (amplitude + 1) * cosOmega);
        a2 = (amplitude + 1) - (amplitude - 1) * cosOmega - shelfTerm;
        break;
    }
    if (!std::isfinite(b0 / a0) || !std::isfinite(b1 / a0) || !std::isfinite(b2 / a0) || !std::isfinite(a1 / a0) ||
        !std::isfinite(a2 / a0)) {
        return {};
    }
    BiquadCoefficients coefficients{convertToFixed(b0 / a0), convertToFixed(b1 / a0), convertToFixed(b2 / a0),
                                    convertToFixed(a1 / a0), convertToFixed(a2 / a0)};
    // Exact zeros of the filter at DC (highpass) and at Nyquist (lowpass).
    if (config.type == BiquadType::highpass) {
        coefficients.b1 = -2 * coefficients.b0;
        coefficients.b2 = coefficients.b0;
    } else if (config.type == BiquadType::lowpass) {
        coefficients.b1 = 2 * coefficients.b0;
        coefficients.b2 = coefficients.b0;
    }
    return coefficients;
}

void filterBiquad(const BiquadCoefficients& coefficients, BiquadState& state, std::int32_t* samples,
                  std::size_t count) {
    for (std::size_t index = 0; index < count; ++index) {
        const std::int32_t input = saturateSample(samples[index]);
        const std::int64_t accumulator = std::int64_t{coefficients.b0} * input +
                                         std::int64_t{coefficients.b1} * state.x1 +
                                         std::int64_t{coefficients.b2} * state.x2 -
                                         std::int64_t{coefficients.a1} * state.y1 -
                                         std::int64_t{coefficients.a2} * state.y2 + state.remainder;
        const std::int64_t output = accumulator >> kFractionBits;
        const std::int32_t saturatedOutput = saturateSample(output);
        state.remainder = saturatedOutput == output ? accumulator - (output << kFractionBits) : 0;
        state.x2 = state.x1;
        state.x1 = input;
        state.y2 = state.y1;
        state.y1 = saturatedOutput;
        samples[index] = saturatedOutput;
    }
}

void followBiquadBypass(BiquadState& state, const std::int32_t* samples, std::size_t count) {
    for (std::size_t index = count >= 2 ? count - 2 : 0; index < count; ++index) {
        const std::int32_t input = saturateSample(samples[index]);
        state.x2 = state.x1;
        state.x1 = input;
        state.y2 = state.y1;
        state.y1 = input;
    }
    state.remainder = 0;
}

bool Biquad::setConfig(const BiquadConfig& config, std::uint32_t sampleRate) {
    return parameters_.publish({config.enabled, computeBiquadCoefficients(config, sampleRate)});
}

void Biquad::process(std::int32_t* samples, std::size_t count) {
    const Parameters& parameters = parameters_.acquire();
    if (parameters.enabled) {
        filterBiquad(parameters.coefficients, state_, samples, count);
    } else {
        followBiquadBypass(state_, samples, count);
    }
}
