#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Per-sample step of a one-pole smoother with the given time constant, Q2.30; control thread only.
inline std::int32_t computeSmoothingCoefficient(double milliseconds, std::uint32_t sampleRate) {
    const double coefficient = 1 - std::exp(-1000 / (milliseconds * sampleRate));
    if (!std::isfinite(coefficient)) {
        return 1 << 30;
    }
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(std::llround(coefficient * (1 << 30)), 1, 1 << 30));
}
