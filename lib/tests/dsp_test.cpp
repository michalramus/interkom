// Fixed-point DSP stages: biquad, eq, compressor, limiter and the chains.

#include "check.hpp"
#include "dsp/Biquad.hpp"
#include "dsp/Compressor.hpp"
#include "dsp/DspChain.hpp"
#include "dsp/DspNode.hpp"
#include "dsp/Eq.hpp"
#include "dsp/Limiter.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <functional>
#include <iostream>
#include <limits>
#include <vector>

// Counts heap allocations so tests can check that produce() never allocates.
std::atomic<std::size_t> allocationCount{0};

void* operator new(std::size_t size) {
    ++allocationCount;
    if (void* memory = std::malloc(size == 0 ? 1 : size)) {
        return memory;
    }
    throw std::bad_alloc();
}

void operator delete(void* memory) noexcept {
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept {
    std::free(memory);
}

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

double convertToDb(double ratio) {
    return 20 * std::log10(ratio);
}

// Analog prototype frequency of a bilinear-transformed filter, relative to its cutoff.
double getWarpedRatio(double frequencyHz, double cutoffHz) {
    return std::tan(kPi * frequencyHz / kSampleRate) / std::tan(kPi * cutoffHz / kSampleRate);
}

double getHighpassDb(double frequencyHz, double cutoffHz, double q) {
    const double ratio = getWarpedRatio(frequencyHz, cutoffHz);
    return convertToDb(ratio * ratio / std::sqrt(std::pow(1 - ratio * ratio, 2) + std::pow(ratio / q, 2)));
}

double getLowpassDb(double frequencyHz, double cutoffHz, double q) {
    const double ratio = getWarpedRatio(frequencyHz, cutoffHz);
    return convertToDb(1 / std::sqrt(std::pow(1 - ratio * ratio, 2) + std::pow(ratio / q, 2)));
}

// Gain in dB of a biquad node on a steady sine.
double measureBiquadDb(const BiquadConfig& config, double frequencyHz) {
    constexpr double kAmplitude = 16000;
    SignalSource source(makeSine(frequencyHz, kAmplitude));
    DspNode<Biquad> node(source, kSampleRate);
    CHECK(node.setConfig(config));
    const std::vector<std::int32_t> samples = runNode(node, 4 * kSampleRate);
    return convertToDb(getSineAmplitude(samples, kSampleRate) / kAmplitude);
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

void highpassSettlesToZeroOnDc() {
    struct Case { std::uint32_t sampleRate; double frequencyHz; };
    for (const Case& testCase : {Case{48000, 10}, Case{12000, 10}, Case{48000, 40}}) {
        const BiquadCoefficients coefficients = computeBiquadCoefficients(
            {true, BiquadType::highpass, testCase.frequencyHz, 0, kButterworthQ}, testCase.sampleRate);
        CHECK(coefficients.b0 + coefficients.b1 + coefficients.b2 == 0);
        BiquadState state;
        std::vector<std::int32_t> samples(testCase.sampleRate * 20, 32767);
        filterBiquad(coefficients, state, samples.data(), samples.size());
        CHECK(samples.back() == 0);
    }
}

void lowpassKeepsDcGain() {
    const BiquadCoefficients coefficients =
        computeBiquadCoefficients({true, BiquadType::lowpass, 100, 0, kButterworthQ}, kSampleRate);
    CHECK(coefficients.b1 == 2 * coefficients.b0 && coefficients.b2 == coefficients.b0);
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
    return convertToDb(getSineAmplitude(runNode(node, 2 * kSampleRate), kSampleRate) / kAmplitude);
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

constexpr double kFullScale = 32767;

double convertFromDbfs(double levelDb) {
    return kFullScale * std::pow(10.0, levelDb / 20);
}

double convertToDbfs(double level) {
    return convertToDb(level / kFullScale);
}

const CompressorConfig kCompressor{true, -20, 3, 5, 100, 0, 0};

// Output level in dBFS of a compressor on a steady sine.
double measureCompressorDbfs(const CompressorConfig& config, double inputDbfs) {
    SignalSource source(makeSine(500, convertFromDbfs(inputDbfs)));
    DspNode<Compressor> node(source, kSampleRate);
    CHECK(node.setConfig(config));
    return convertToDbfs(getSineAmplitude(runNode(node, 2 * kSampleRate), kSampleRate));
}

void compressorSteadyStateFollowsRatio() {
    CHECK(isNear(measureCompressorDbfs(kCompressor, -6), -20 + 14.0 / 3, 1));
    CHECK(isNear(measureCompressorDbfs({true, -30, 4, 5, 100, 0, 0}, -10), -30 + 20.0 / 4, 1));
    CHECK(isNear(measureCompressorDbfs(kCompressor, -30), -30, 0.1));
    CompressorConfig withMakeup = kCompressor;
    withMakeup.makeupDb = 6;
    CHECK(isNear(measureCompressorDbfs(withMakeup, -30), -24, 0.1));
    CompressorConfig withKnee = kCompressor;
    withKnee.kneeDb = 10;
    CHECK(isNear(measureCompressorDbfs(withKnee, -6), -20 + 14.0 / 3, 1));
    CHECK(isNear(measureCompressorDbfs(withKnee, -20), -20 - 2.0 / 3 * 25 / 20, 0.5));
}

// Output in dBFS of a compressor on a DC step at stepIndex from lowDbfs to highDbfs.
std::vector<double> runCompressorStep(double fromDbfsLevel, double toDbfsLevel, std::size_t stepIndex) {
    const auto fromLevel = static_cast<std::int32_t>(convertFromDbfs(fromDbfsLevel));
    const auto toLevel = static_cast<std::int32_t>(convertFromDbfs(toDbfsLevel));
    SignalSource source([=](std::uint64_t index) { return index < stepIndex ? fromLevel : toLevel; });
    DspNode<Compressor> node(source, kSampleRate);
    CHECK(node.setConfig(kCompressor));
    std::vector<double> gainsDb;
    for (std::int32_t sample : runNode(node, stepIndex + kSampleRate)) {
        gainsDb.push_back(convertToDbfs(sample));
    }
    return gainsDb;
}

std::size_t getSampleAfterMs(std::size_t stepIndex, double milliseconds) {
    return stepIndex + static_cast<std::size_t>(milliseconds * kSampleRate / 1000);
}

void compressorAttackAndReleaseTakeTheirTime() {
    const std::size_t stepIndex = kSampleRate;
    const double compressedDbfs = -20 + 14.0 / 3;
    const std::vector<double> attackDbfs = runCompressorStep(-40, -6, stepIndex);
    CHECK(attackDbfs[getSampleAfterMs(stepIndex, 0.5)] > compressedDbfs + 3);
    CHECK(isNear(attackDbfs[getSampleAfterMs(stepIndex, 20)], compressedDbfs, 1));
    CHECK(isNear(attackDbfs[getSampleAfterMs(stepIndex, 300)], compressedDbfs, 0.3));
    const std::vector<double> releaseDbfs = runCompressorStep(-6, -30, stepIndex);
    CHECK(releaseDbfs[getSampleAfterMs(stepIndex, 100)] < -31);
    CHECK(isNear(releaseDbfs[getSampleAfterMs(stepIndex, 400)], -30, 0.1));
}

// Output of a compressor on DC at firstLevel, then at secondLevel, after the given seconds.
std::int32_t runCompressorDc(const CompressorConfig& config, std::int32_t firstLevel, std::int32_t secondLevel,
                             std::size_t switchSecond, std::size_t totalSeconds) {
    SignalSource source([=](std::uint64_t index) { return index < switchSecond * kSampleRate ? firstLevel : secondLevel; });
    DspNode<Compressor> node(source, kSampleRate);
    CHECK(node.setConfig(config));
    return runNode(node, totalSeconds * kSampleRate).back();
}

void compressorSlowTimesStillConverge() {
    const auto level = static_cast<std::int32_t>(convertFromDbfs(-50));
    const std::int32_t expected = static_cast<std::int32_t>(convertFromDbfs(-60 + 10.0 / 4));
    const std::int32_t attackOutput = runCompressorDc({true, -60, 4, 1000, 100, 0, 0}, level, level, 0, 10);
    CHECK(std::abs(attackOutput - expected) <= 2);
    const std::int32_t releaseOutput = runCompressorDc({true, -60, 4, 5, 5000, 0, 0}, level, 10, 1, 40);
    CHECK(std::abs(releaseOutput - 10) <= 1);
}

void nonFiniteParametersBypassTheStage() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    const BiquadCoefficients unity;
    const BiquadCoefficients designed = computeBiquadCoefficients({true, BiquadType::peaking, nan, 6, 1}, kSampleRate);
    CHECK(designed.b0 == unity.b0 && designed.b1 == 0 && designed.a1 == 0);
    SignalSource referenceSource(makeSine(440, 10000));
    const std::vector<std::int32_t> input = runNode(referenceSource, 64);
    SignalSource compressorSource(makeSine(440, 10000));
    DspNode<Compressor> compressorNode(compressorSource, kSampleRate);
    CHECK(compressorNode.setConfig(CompressorConfig{true, nan, 3, 5, 100, 0, 0}));
    CHECK(runNode(compressorNode, 64) == input);
    SignalSource limiterSource(makeSine(440, 10000));
    DspNode<Limiter> limiterNode(limiterSource, kSampleRate);
    CHECK(limiterNode.setConfig(LimiterConfig{true, infinity, 50}));
    CHECK(runNode(limiterNode, 64) == input);
}

std::int32_t getPeak(const std::vector<std::int32_t>& samples) {
    std::int64_t peak = 0;
    for (std::int32_t sample : samples) {
        peak = std::max<std::int64_t>(peak, std::abs(std::int64_t{sample}));
    }
    return static_cast<std::int32_t>(peak);
}

void limiterNeverExceedsCeiling() {
    const auto ceiling = static_cast<std::int32_t>(convertFromDbfs(-1));
    const std::vector<std::function<std::int32_t(std::uint64_t)>> signals = {
        makeSine(440, kFullScale),
        makeSine(1000, 1e9),
        [](std::uint64_t index) {
            return index % 3 == 0 ? std::numeric_limits<std::int32_t>::min() : std::numeric_limits<std::int32_t>::max();
        },
        [](std::uint64_t index) { return static_cast<std::int32_t>(index * 2654435761u); },
    };
    for (const auto& signal : signals) {
        SignalSource source(signal);
        DspNode<Limiter> node(source, kSampleRate);
        CHECK(node.setConfig(LimiterConfig{true, -1, 50}));
        CHECK(getPeak(runNode(node, kSampleRate)) <= ceiling);
    }
}

void limiterPassesQuietSignalAndReleases() {
    SignalSource quietSource(makeSine(440, convertFromDbfs(-12)));
    SignalSource reference(makeSine(440, convertFromDbfs(-12)));
    DspNode<Limiter> quietNode(quietSource, kSampleRate);
    CHECK(quietNode.setConfig(LimiterConfig{true, -1, 50}));
    CHECK(runNode(quietNode, kSampleRate) == runNode(reference, kSampleRate));

    const std::size_t stepIndex = kSampleRate;
    SignalSource stepSource([=](std::uint64_t index) {
        return static_cast<std::int32_t>(index < stepIndex ? 200000 : 10000);
    });
    DspNode<Limiter> stepNode(stepSource, kSampleRate);
    CHECK(stepNode.setConfig(LimiterConfig{true, -1, 50}));
    const std::vector<std::int32_t> samples = runNode(stepNode, 2 * kSampleRate);
    CHECK(samples[getSampleAfterMs(stepIndex, 10)] < 5000);
    CHECK(samples[getSampleAfterMs(stepIndex, 500)] >= 9990);
    CHECK(samples.back() == 10000);
}

InputDspConfig makeFullInputConfig() {
    InputDspConfig config;
    config.highpass = {true, 80};
    config.lowpass = {true, 5000};
    config.eq.bands[0] = {true, BiquadType::peaking, 1000, 3, 1.0};
    config.eq.bands[1] = {true, BiquadType::highShelf, 3000, -3, kButterworthQ};
    config.compressor = kCompressor;
    config.limiter = {true, -1, 50};
    return config;
}

void disabledChainIsBitExact() {
    SignalSource source([](std::uint64_t index) { return static_cast<std::int32_t>(index * 2654435761u); });
    SignalSource reference([](std::uint64_t index) { return static_cast<std::int32_t>(index * 2654435761u); });
    DspChain chain(source, kSampleRate);
    CHECK(chain.setConfig(InputDspConfig{}));
    CHECK(runNode(chain, 1000) == runNode(reference, 1000));
}

void outputChainLimitsByDefault() {
    SignalSource source(makeSine(440, 4 * kFullScale));
    DspChain chain(source, kSampleRate);
    CHECK(chain.setConfig(OutputDspConfig{}));
    CHECK(getPeak(runNode(chain, kSampleRate)) <= static_cast<std::int32_t>(convertFromDbfs(-1)));
}

void inputChainRunsEveryStage() {
    SignalSource source([](std::uint64_t index) {
        return 15000 + static_cast<std::int32_t>(std::lround(30000 * std::sin(2 * kPi * 1000 * static_cast<double>(index) / kSampleRate)));
    });
    DspChain chain(source, kSampleRate);
    CHECK(chain.setConfig(makeFullInputConfig()));
    const std::vector<std::int32_t> samples = runNode(chain, 2 * kSampleRate);
    const std::vector<std::int32_t> lastSecond(samples.end() - kSampleRate, samples.end());
    std::int64_t sum = 0;
    for (std::int32_t sample : lastSecond) {
        sum += sample;
    }
    CHECK(std::abs(sum / static_cast<std::int64_t>(kSampleRate)) < 50);
    CHECK(getPeak(lastSecond) <= static_cast<std::int32_t>(convertFromDbfs(-1)));
    CHECK(getPeak(lastSecond) < 25000);
}

void updatesWhileRunningKeepOutputContinuous() {
    SignalSource source(makeSine(200, 10000));
    DspChain chain(source, kSampleRate);
    InputDspConfig config = makeFullInputConfig();
    config.compressor.enabled = false;
    std::vector<std::int32_t> samples;
    for (int chunk = 0; chunk < 2000; ++chunk) {
        config.highpass.frequencyHz = chunk % 2 == 0 ? 60 : 120;
        config.eq.bands[0].gainDb = chunk % 3 == 0 ? -6 : 6;
        config.eq.bands[1].enabled = chunk % 5 != 0;
        CHECK(chain.setConfig(config));
        const std::int32_t* chunkSamples = chain.pull(nextTick++);
        samples.insert(samples.end(), chunkSamples, chunkSamples + kFrames);
    }
    std::int64_t largestStep = 0;
    for (std::size_t index = kSampleRate; index < samples.size(); ++index) {
        largestStep = std::max<std::int64_t>(largestStep, std::abs(std::int64_t{samples[index]} - samples[index - 1]));
    }
    CHECK(largestStep < 2500);
    CHECK(getPeak(samples) < 20000);
}

void publishWaitsForTheNextTick() {
    SignalSource source(makeSine(200, 10000));
    DspChain chain(source, kSampleRate);
    CHECK(chain.setConfig(OutputDspConfig{}));
    CHECK(chain.setConfig(OutputDspConfig{}));
    CHECK(!chain.setConfig(OutputDspConfig{}));
    chain.pull(nextTick++);
    CHECK(chain.setConfig(OutputDspConfig{}));
}

void produceDoesNotAllocate() {
    SignalSource source(makeSine(300, 20000));
    DspChain chain(source, kSampleRate);
    CHECK(chain.setConfig(makeFullInputConfig()));
    const std::size_t allocationsBefore = allocationCount.load();
    for (int chunk = 0; chunk < 100; ++chunk) {
        chain.pull(nextTick++);
    }
    CHECK(allocationCount.load() == allocationsBefore);
}

} // namespace

int main() {
    disabledChainIsBitExact();
    outputChainLimitsByDefault();
    inputChainRunsEveryStage();
    updatesWhileRunningKeepOutputContinuous();
    publishWaitsForTheNextTick();
    produceDoesNotAllocate();
    limiterNeverExceedsCeiling();
    limiterPassesQuietSignalAndReleases();
    compressorSteadyStateFollowsRatio();
    compressorAttackAndReleaseTakeTheirTime();
    compressorSlowTimesStillConverge();
    nonFiniteParametersBypassTheStage();
    eqAppliesEnabledBandsOnly();
    highpassMatchesAnalyticMagnitude();
    lowpassMatchesAnalyticMagnitude();
    peakingAndShelvesReachTheirGain();
    highpassRejectsDc();
    highpassSettlesToZeroOnDc();
    lowpassKeepsDcGain();
    fullScaleInputSaturatesWithoutWrapping();
    disabledBiquadIsBitExact();
    std::cout << "dsp tests passed\n";
    return 0;
}
