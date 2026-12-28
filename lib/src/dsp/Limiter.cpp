#include "dsp/Limiter.hpp"

#include "dsp/Smoothing.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {

constexpr std::int64_t kUnityGain = std::int64_t{1} << 30;

} // namespace

bool Limiter::setConfig(const LimiterConfig& config, std::uint32_t sampleRate) {
    Parameters nextParameters;
    const double ceilingLevel = 32767 * std::pow(10.0, config.ceilingDb / 20);
    const bool isFinite = std::isfinite(ceilingLevel) && std::isfinite(config.releaseMs);
    nextParameters.enabled = config.enabled && isFinite;
    if (!isFinite) {
        return parameters_.publish(nextParameters);
    }
    nextParameters.ceilingLevel = std::max<std::int64_t>(1, static_cast<std::int64_t>(std::min(ceilingLevel, 2147483647.0)));
    nextParameters.releaseCoefficient = computeSmoothingCoefficient(config.releaseMs, sampleRate);
    return parameters_.publish(nextParameters);
}

void Limiter::process(std::int32_t* samples, std::size_t count) {
    const Parameters& parameters = parameters_.acquire();
    if (!parameters.enabled) {
        return;
    }
    const std::int64_t ceilingLevel = parameters.ceilingLevel;
    for (std::size_t index = 0; index < count; ++index) {
        const std::int64_t sample = samples[index];
        const std::int64_t magnitude = std::abs(sample);
        const std::int64_t targetGain = magnitude > ceilingLevel ? (ceilingLevel << 30) / magnitude : kUnityGain;
        if (targetGain < gain_) {
            gain_ = targetGain;
        } else {
            // Rounded up so the gain reaches unity exactly.
            gain_ += ((targetGain - gain_) * parameters.releaseCoefficient + kUnityGain - 1) >> 30;
        }
        const std::int64_t limitedMagnitude = std::min((magnitude * gain_) >> 30, ceilingLevel);
        samples[index] = static_cast<std::int32_t>(sample < 0 ? -limitedMagnitude : limitedMagnitude);
    }
}
