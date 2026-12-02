#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <limits>
#include <utility>

// Sample-width conversions: int64 accumulators -> int32 internal audio -> int16 L16
// (what the wire and the devices take). All saturate, never wrap.

// int64 accumulator (mixer sum, subtractor difference) -> int32 internal audio.
inline std::int32_t toInt32(std::int64_t value) {
    constexpr std::int64_t low = std::numeric_limits<std::int32_t>::min();
    constexpr std::int64_t high = std::numeric_limits<std::int32_t>::max();
    return static_cast<std::int32_t>(std::clamp(value, low, high));
}

// int32 internal audio -> int16 L16.
inline std::int16_t toL16(std::int32_t sample) {
    constexpr std::int32_t low = std::numeric_limits<std::int16_t>::min();
    constexpr std::int32_t high = std::numeric_limits<std::int16_t>::max();
    return static_cast<std::int16_t>(std::clamp(sample, low, high));
}

// toL16, written big-endian (network order) to out[0..1]: one L16 RTP sample.
inline void writeL16BigEndian(std::int32_t sample, std::uint8_t* out) {
    const auto value = static_cast<std::uint16_t>(toL16(sample));
    out[0] = static_cast<std::uint8_t>(value >> 8);
    out[1] = static_cast<std::uint8_t>(value);
}

// Config field (uint32) -> a component's narrower member. Guarantees only that
// the value is in To's range (asserted in debug builds, a plain cast in release);
// it knows nothing of validate()'s tighter caps. validate() (Config.hpp) is what
// keeps real configs well inside To.
template <typename To, typename From>
constexpr To narrowed(From value) {
    assert(std::in_range<To>(value) && "config value exceeds the component's range; run validate()");
    return static_cast<To>(value);
}
