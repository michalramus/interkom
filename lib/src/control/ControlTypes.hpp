#pragma once

#include <chrono>
#include <cstdint>

namespace control {

using ConnectionId = std::uint64_t;
using SteadyTime = std::chrono::steady_clock::time_point;

} // namespace control
