#pragma once

#include <cstddef>
#include <cstdint>

// Interleaved device sample formats (WASAPI) and conversions to and from the
// mono int32 audio the rest of the client uses.

enum class SampleType { Int16, Float32 };

struct DeviceSampleFormat {
    std::uint16_t channels = 1;
    SampleType sampleType = SampleType::Int16;
};

// Bytes of one interleaved frame: every channel's sample.
std::uint32_t getBytesPerFrame(const DeviceSampleFormat& format);

// Interleaved device frames to mono int32 in the int16 range, channels averaged.
void downmixToMono(const std::byte* deviceFrames, std::uint32_t frames,
                   const DeviceSampleFormat& format, std::int32_t* monoSamples);

// Mono int32 to interleaved device frames, clamped to int16 and copied to every channel.
void upmixFromMono(const std::int32_t* monoSamples, std::uint32_t frames,
                   const DeviceSampleFormat& format, std::byte* deviceFrames);

// How long frames last at sampleRate, in 100 ns units (WASAPI REFERENCE_TIME), rounded.
std::int64_t getDurationHns(std::uint32_t frames, std::uint32_t sampleRate);

// Frames a render buffer can take now: its size minus what is still queued, never below 0.
std::uint32_t getWritableFrames(std::uint32_t bufferFrames, std::uint32_t paddingFrames);
