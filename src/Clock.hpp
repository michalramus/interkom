#pragma once

#include "audio/AudioConfig.hpp"

#include <chrono>
#include <cstdint>

// Deadline of tick number `tick`, computed from the start so no rounding
// accumulates (a per-tick period truncated to whole us drifts ~400 ppm at
// 48 kHz / 40 frames). Whole seconds are split off first, so the product
// stays far inside uint64: remainder < sampleRate <= 2^32, times 1e9 < 2^63.
// tick * framesPerChunk would need 1.8e19 frames to wrap; the nanosecond
// result holds ~292 years.
inline std::chrono::steady_clock::time_point tickDeadline(std::chrono::steady_clock::time_point start,
                                                          std::uint64_t tick,
                                                          const AudioConfig& audio) {
    const std::uint64_t frames = tick * audio.framesPerChunk;
    const std::uint64_t seconds = frames / audio.sampleRate;
    const std::uint64_t rest = frames % audio.sampleRate;
    const std::uint64_t ns = seconds * 1'000'000'000ull + rest * 1'000'000'000ull / audio.sampleRate;
    return start + std::chrono::nanoseconds(static_cast<std::int64_t>(ns));
}

// Length of one chunk in nanoseconds.
inline std::uint32_t getChunkPeriodNs(const AudioConfig& audio) {
    return static_cast<std::uint32_t>(std::uint64_t{audio.framesPerChunk} * 1'000'000'000ull / audio.sampleRate);
}
