#include "dsp/DspChain.hpp"

#include <algorithm>

namespace {

constexpr double kButterworthQ = 0.70710678118654752440;

BiquadConfig makeBiquadConfig(const FilterConfig& filter, BiquadType type) {
    return {filter.enabled, type, filter.frequencyHz, 0, kButterworthQ};
}

} // namespace

DspChain::DspChain(Input& source, std::uint32_t sampleRate)
    : Input(source.frames()), source_(source), sampleRate_(sampleRate), chunk_(source.frames()) {}

bool DspChain::setConfig(const InputDspConfig& config) {
    bool isPublished = highpass_.setConfig(makeBiquadConfig(config.highpass, BiquadType::highpass), sampleRate_);
    isPublished = lowpass_.setConfig(makeBiquadConfig(config.lowpass, BiquadType::lowpass), sampleRate_) && isPublished;
    isPublished = eq_.setConfig(config.eq, sampleRate_) && isPublished;
    isPublished = compressor_.setConfig(config.compressor, sampleRate_) && isPublished;
    return limiter_.setConfig(config.limiter, sampleRate_) && isPublished;
}

bool DspChain::setConfig(const OutputDspConfig& config) {
    InputDspConfig limiterOnly;
    limiterOnly.limiter = config.limiter;
    return setConfig(limiterOnly);
}

const std::int32_t* DspChain::produce() {
    const std::int32_t* sourceChunk = source_.pull(tick());
    std::copy(sourceChunk, sourceChunk + chunk_.size(), chunk_.begin());
    highpass_.process(chunk_.data(), chunk_.size());
    lowpass_.process(chunk_.data(), chunk_.size());
    eq_.process(chunk_.data(), chunk_.size());
    compressor_.process(chunk_.data(), chunk_.size());
    limiter_.process(chunk_.data(), chunk_.size());
    return chunk_.data();
}
