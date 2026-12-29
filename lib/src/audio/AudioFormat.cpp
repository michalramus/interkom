#include "audio/AudioFormat.hpp"

#include "Converters.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr float kInt16Scale = 32768.0F;

// One device sample as int32 in the int16 range.
std::int32_t readSample(const std::byte* sample, SampleType sampleType) {
    if (sampleType == SampleType::Int16) {
        std::int16_t value = 0;
        std::memcpy(&value, sample, sizeof(value));
        return value;
    }
    float value = 0;
    std::memcpy(&value, sample, sizeof(value));
    const float scaledSample = std::clamp(value * kInt16Scale, -kInt16Scale, kInt16Scale - 1.0F);
    return static_cast<std::int32_t>(std::lround(scaledSample));
}

// Writes one int32 sample, clamped to int16, as a device sample.
void writeSample(std::int32_t value, SampleType sampleType, std::byte* sample) {
    const std::int16_t clampedSample = toL16(value);
    if (sampleType == SampleType::Int16) {
        std::memcpy(sample, &clampedSample, sizeof(clampedSample));
        return;
    }
    const float scaledSample = static_cast<float>(clampedSample) / kInt16Scale;
    std::memcpy(sample, &scaledSample, sizeof(scaledSample));
}

std::uint32_t getBytesPerSample(SampleType sampleType) {
    return sampleType == SampleType::Int16 ? sizeof(std::int16_t) : sizeof(float);
}

} // namespace

std::uint32_t getBytesPerFrame(const DeviceSampleFormat& format) {
    return format.channels * getBytesPerSample(format.sampleType);
}

void downmixToMono(const std::byte* deviceFrames, std::uint32_t frames,
                   const DeviceSampleFormat& format, std::int32_t* monoSamples) {
    const std::uint32_t bytesPerSample = getBytesPerSample(format.sampleType);
    const std::uint32_t bytesPerFrame = getBytesPerFrame(format);
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        const std::byte* frameStart = deviceFrames + std::size_t{frame} * bytesPerFrame;
        std::int64_t channelSum = 0;
        for (std::uint16_t channel = 0; channel < format.channels; ++channel) {
            channelSum += readSample(frameStart + std::size_t{channel} * bytesPerSample,
                                     format.sampleType);
        }
        monoSamples[frame] = static_cast<std::int32_t>(channelSum / format.channels);
    }
}

void upmixFromMono(const std::int32_t* monoSamples, std::uint32_t frames,
                   const DeviceSampleFormat& format, std::byte* deviceFrames) {
    const std::uint32_t bytesPerSample = getBytesPerSample(format.sampleType);
    const std::uint32_t bytesPerFrame = getBytesPerFrame(format);
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        std::byte* frameStart = deviceFrames + std::size_t{frame} * bytesPerFrame;
        for (std::uint16_t channel = 0; channel < format.channels; ++channel) {
            writeSample(monoSamples[frame], format.sampleType,
                        frameStart + std::size_t{channel} * bytesPerSample);
        }
    }
}

std::int64_t getDurationHns(std::uint32_t frames, std::uint32_t sampleRate) {
    constexpr std::int64_t kHnsPerSecond = 10'000'000;
    const std::int64_t scaledDuration = std::int64_t{frames} * kHnsPerSecond;
    return (scaledDuration + sampleRate / 2) / sampleRate;
}

std::uint32_t getWritableFrames(std::uint32_t bufferFrames, std::uint32_t paddingFrames) {
    return paddingFrames >= bufferFrames ? 0 : bufferFrames - paddingFrames;
}
