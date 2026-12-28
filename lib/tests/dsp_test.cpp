// Fixed-point DSP stages: biquad, eq, compressor, limiter and the chains.

#include "check.hpp"
#include "dsp/Biquad.hpp"
#include "dsp/DspNode.hpp"
#include "dsp/Eq.hpp"

#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <vector>

namespace {

constexpr std::uint32_t kSampleRate = 12000;
constexpr std::uint32_t kFrames = 32;
constexpr double kPi = 3.14159265358979323846;
constexpr double kButterworthQ = 0.70710678118654752440;

// Emits a signal given as a function of the sample index.
class SignalSource final : public Input {
  public:
    explicit SignalSource(std::function<std::int32_t(std::uint64_t)> signal)
        : Input(kFrames), signal_(std::move(signal)), chunk_(kFrames) {}

  protected:
    const std::int32_t* produce() override {
        for (std::int32_t& sample : chunk_) {
            sample = signal_(sampleIndex_++);
        }
        return chunk_.data();
    }

  private:
    std::function<std::int32_t(std::uint64_t)> signal_;
    std::vector<std::int32_t> chunk_;
    std::uint64_t sampleIndex_ = 0;
};

std::function<std::int32_t(std::uint64_t)> makeSine(double frequencyHz, double amplitude) {
    return [=](std::uint64_t index) {
        return static_cast<std::int32_t>(
            std::lround(amplitude * std::sin(2 * kPi * frequencyHz * static_cast<double>(index) / kSampleRate)));
    };
}

std::uint64_t nextTick = 1;

// Pulls the node for at least sampleCount samples.
std::vector<std::int32_t> runNode(Input& node, std::size_t sampleCount) {
    std::vector<std::int32_t> samples;
    while (samples.size() < sampleCount) {
        const std::int32_t* chunk = node.pull(nextTick++);
        samples.insert(samples.end(), chunk, chunk + node.frames());
    }
    return samples;
}

// Peak amplitude of a sine from the RMS of the last sampleCount samples.
double getSineAmplitude(const std::vector<std::int32_t>& samples, std::size_t sampleCount) {
    double sumOfSquares = 0;
    for (std::size_t index = samples.size() - sampleCount; index < samples.size(); ++index) {
        sumOfSquares += static_cast<double>(samples[index]) * samples[index];
    }
    return std::sqrt(2 * sumOfSquares / static_cast<double>(sampleCount));
}

double toDb(double ratio) {
    return 20 * std::log10(ratio);
}

// Analog prototype frequency of a bilinear-transformed filter, relative to its cutoff.
double getWarpedRatio(double frequencyHz, double cutoffHz) {
    return std::tan(kPi * frequencyHz / kSampleRate) / std::tan(kPi * cutoffHz / kSampleRate);
}

double getHighpassDb(double frequencyHz, double cutoffHz, double q) {
    const double ratio = getWarpedRatio(frequencyHz, cutoffHz);
    return toDb(ratio * ratio / std::sqrt(std::pow(1 - ratio * ratio, 2) + std::pow(ratio / q, 2)));
}

double getLowpassDb(double frequencyHz, double cutoffHz, double q) {
    const double ratio = getWarpedRatio(frequencyHz, cutoffHz);
    return toDb(1 / std::sqrt(std::pow(1 - ratio * ratio, 2) + std::pow(ratio / q, 2)));
}

// Gain in dB of a biquad node on a steady sine.
double measureBiquadDb(const BiquadConfig& config, double frequencyHz) {
    constexpr double kAmplitude = 16000;
    SignalSource source(makeSine(frequencyHz, kAmplitude));
    DspNode<Biquad> node(source, kSampleRate);
    CHECK(node.setConfig(config));
    const std::vector<std::int32_t> samples = runNode(node, 4 * kSampleRate);
    return toDb(getSineAmplitude(samples, kSampleRate) / kAmplitude);
}

bool isNear(double value, double expected, double tolerance) {
    return std::fabs(value - expected) <= tolerance;
}

void highpassMatchesAnalyticMagnitude() {
    const BiquadConfig highpass{true, BiquadType::highpass, 80, 0, kButterworthQ};
    for (const double frequencyHz : {20.0, 80.0, 1000.0}) {
        const double measuredDb = measureBiquadDb(highpass, frequencyHz);
        const double expectedDb = getHighpassDb(frequencyHz, 80, kButterworthQ);
        if (!isNear(measuredDb, expectedDb, 0.2)) {
            std::cerr << frequencyHz << " Hz: " << measuredDb << " dB, expected " << expectedDb << "\n";
        }
        CHECK(isNear(measuredDb, expectedDb, 0.2));
    }
}

void lowpassMatchesAnalyticMagnitude() {
    const BiquadConfig lowpass{true, BiquadType::lowpass, 3000, 0, kButterworthQ};
    for (const double frequencyHz : {500.0, 3000.0, 5000.0}) {
        CHECK(isNear(measureBiquadDb(lowpass, frequencyHz), getLowpassDb(frequencyHz, 3000, kButterworthQ), 0.2));
    }
}

void peakingAndShelvesReachTheirGain() {
    CHECK(isNear(measureBiquadDb({true, BiquadType::peaking, 1000, 6, 1.0}, 1000), 6, 0.1));
    CHECK(isNear(measureBiquadDb({true, BiquadType::peaking, 1000, -6, 1.0}, 1000), -6, 0.1));
    CHECK(isNear(measureBiquadDb({true, BiquadType::peaking, 1000, 6, 1.0}, 4000), 0, 0.5));
    CHECK(isNear(measureBiquadDb({true, BiquadType::lowShelf, 300, 6, kButterworthQ}, 30), 6, 0.2));
    CHECK(isNear(measureBiquadDb({true, BiquadType::highShelf, 2000, -6, kButterworthQ}, 5500), -6, 0.3));
}

void highpassRejectsDc() {
    SignalSource source([](std::uint64_t) { return 20000; });
    DspNode<Biquad> node(source, kSampleRate);
    CHECK(node.setConfig(BiquadConfig{true, BiquadType::highpass, 80, 0, kButterworthQ}));
    const std::vector<std::int32_t> samples = runNode(node, 2 * kSampleRate);
    for (std::size_t index = samples.size() - kSampleRate; index < samples.size(); ++index) {
        CHECK(samples[index] == 0);
    }
}

void fullScaleInputSaturatesWithoutWrapping() {
    constexpr std::int32_t kMax = std::numeric_limits<std::int32_t>::max();
    SignalSource source([](std::uint64_t index) {
        return (index / 7) % 2 == 0 ? kMax : std::numeric_limits<std::int32_t>::min();
    });
    DspNode<Biquad> node(source, kSampleRate);
    CHECK(node.setConfig(BiquadConfig{true, BiquadType::peaking, 800, 15, 0.5}));
    const std::vector<std::int32_t> samples = runNode(node, kSampleRate);
    for (std::size_t index = 0; index < samples.size(); ++index) {
        const bool isPositiveHalf = (index / 7) % 2 == 0;
        // Each half starts with the overshoot of the boost, which must keep its sign.
        if (index % 7 == 0 && index > 0) {
            CHECK(isPositiveHalf ? samples[index] > 0 : samples[index] < 0);
        }
    }
}

void disabledBiquadIsBitExact() {
    SignalSource source([](std::uint64_t index) { return static_cast<std::int32_t>(index * 2654435761u); });
    SignalSource reference([](std::uint64_t index) { return static_cast<std::int32_t>(index * 2654435761u); });
    DspNode<Biquad> node(source, kSampleRate);
    CHECK(node.setConfig(BiquadConfig{false, BiquadType::highpass, 80, 0, kButterworthQ}));
    CHECK(runNode(node, 1000) == runNode(reference, 1000));
}

// Gain in dB of an eq node on a steady sine.
double measureEqDb(const EqConfig& config, double frequencyHz) {
    constexpr double kAmplitude = 8000;
    SignalSource source(makeSine(frequencyHz, kAmplitude));
    DspNode<Eq> node(source, kSampleRate);
    CHECK(node.setConfig(config));
    return toDb(getSineAmplitude(runNode(node, 2 * kSampleRate), kSampleRate) / kAmplitude);
}

void eqAppliesEnabledBandsOnly() {
    EqConfig eq;
    eq.bands[0] = {true, BiquadType::peaking, 1000, 6, 2.0};
    eq.bands[1] = {false, BiquadType::peaking, 1000, 6, 2.0};
    eq.bands[3] = {true, BiquadType::peaking, 3000, -6, 2.0};
    CHECK(isNear(measureEqDb(eq, 1000), 6, 0.2));
    CHECK(isNear(measureEqDb(eq, 3000), -6, 0.2));
    CHECK(isNear(measureEqDb(EqConfig{}, 1000), 0, 0.01));
}

} // namespace

int main() {
    eqAppliesEnabledBandsOnly();
    highpassMatchesAnalyticMagnitude();
    lowpassMatchesAnalyticMagnitude();
    peakingAndShelvesReachTheirGain();
    highpassRejectsDc();
    fullScaleInputSaturatesWithoutWrapping();
    disabledBiquadIsBitExact();
    std::cout << "dsp tests passed\n";
    return 0;
}
