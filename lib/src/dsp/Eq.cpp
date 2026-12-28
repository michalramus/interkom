#include "dsp/Eq.hpp"

bool Eq::setConfig(const EqConfig& config, std::uint32_t sampleRate) {
    Parameters nextParameters;
    for (std::size_t band = 0; band < kMaxEqBands; ++band) {
        nextParameters.isBandEnabled[band] = config.bands[band].enabled;
        nextParameters.coefficients[band] = computeBiquadCoefficients(config.bands[band], sampleRate);
    }
    return parameters_.publish(nextParameters);
}

void Eq::process(std::int32_t* samples, std::size_t count) {
    const Parameters& parameters = parameters_.acquire();
    for (std::size_t band = 0; band < kMaxEqBands; ++band) {
        if (parameters.isBandEnabled[band]) {
            filterBiquad(parameters.coefficients[band], states_[band], samples, count);
        } else {
            followBiquadBypass(states_[band], samples, count);
        }
    }
}
