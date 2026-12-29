#pragma once

#include <chrono>
#include <string>

using StateTime = std::chrono::system_clock::time_point;

// `2026-12-28T20:15:00Z`.
std::string formatIsoUtc(StateTime time);
