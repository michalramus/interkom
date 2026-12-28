#pragma once

#include "jitter/JitterBuffer.hpp"

#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>

// Reads an INI-like file ([jitter] section, key = value) onto the config; keys not in the file keep their value.
// Returns the first error with its line number, README, Config file.
std::optional<std::string> loadJitterConfig(const std::string& path, JitterConfig& config);

// The same for any stream; sourceName is used in the error messages.
std::optional<std::string> parseJitterConfig(std::istream& input, std::string_view sourceName, JitterConfig& config);
