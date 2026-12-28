#include "ConfigFile.hpp"

#include <charconv>
#include <cstdint>
#include <fstream>
#include <istream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

struct NumberKey {
    std::string_view name;
    std::uint32_t JitterConfig::*field;
};

constexpr NumberKey kNumberKeys[] = {
    {"startLevel", &JitterConfig::startLevel},
    {"inboxChunks", &JitterConfig::inboxChunks},
    {"storeChunks", &JitterConfig::storeChunks},
    {"resyncChunks", &JitterConfig::resyncChunks},
    {"growLateEvents", &JitterConfig::growLateEvents},
    {"growLateRunChunks", &JitterConfig::growLateRunChunks},
    {"growWindowMs", &JitterConfig::growWindowMs},
    {"shrinkHoldMs", &JitterConfig::shrinkHoldMs},
    {"shrinkMarginChunks", &JitterConfig::shrinkMarginChunks},
    {"shrinkAllowedLost", &JitterConfig::shrinkAllowedLost},
    {"depthSmoothingPulls", &JitterConfig::depthSmoothingPulls},
    {"adjustDeadbandSamples", &JitterConfig::adjustDeadbandSamples},
    {"adjustEveryPulls", &JitterConfig::adjustEveryPulls},
    {"marginFromChunks", &JitterConfig::marginFromChunks},
    {"maxHoleChunks", &JitterConfig::maxHoleChunks},
};

std::string_view trimSpaces(std::string_view text) {
    constexpr std::string_view kSpaces = " \t\r";
    const auto first = text.find_first_not_of(kSpaces);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(kSpaces) - first + 1);
}

// A whole decimal number that fits uint32, or nothing.
std::optional<std::uint32_t> parseNumber(std::string_view text) {
    std::uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

std::optional<std::vector<std::uint32_t>> parseNumberList(std::string_view text) {
    std::vector<std::uint32_t> numbers;
    while (true) {
        const auto comma = text.find(',');
        const auto number = parseNumber(trimSpaces(text.substr(0, comma)));
        if (!number) {
            return std::nullopt;
        }
        numbers.push_back(*number);
        if (comma == std::string_view::npos) {
            return numbers;
        }
        text.remove_prefix(comma + 1);
    }
}

} // namespace

std::optional<std::string> parseJitterConfig(std::istream& input, std::string_view sourceName, JitterConfig& config) {
    bool isInJitterSection = false;
    std::string line;
    for (unsigned lineNumber = 1; std::getline(input, line); ++lineNumber) {
        const auto fail = [&](const std::string& message) {
            return std::string(sourceName) + ":" + std::to_string(lineNumber) + ": " + message;
        };
        const std::string_view text = trimSpaces(line);
        if (text.empty() || text.front() == '#') {
            continue;
        }
        if (text.front() == '[') {
            if (text.back() != ']') {
                return fail("malformed line");
            }
            const std::string_view sectionName = trimSpaces(text.substr(1, text.size() - 2));
            if (sectionName != "jitter") {
                return fail("unknown section '" + std::string(sectionName) + "'");
            }
            isInJitterSection = true;
            continue;
        }
        const auto equals = text.find('=');
        if (equals == std::string_view::npos) {
            return fail("malformed line");
        }
        const std::string_view key = trimSpaces(text.substr(0, equals));
        const std::string_view value = trimSpaces(text.substr(equals + 1));
        if (key.empty()) {
            return fail("malformed line");
        }
        if (!isInJitterSection) {
            return fail("key '" + std::string(key) + "' outside a section");
        }
        const NumberKey* numberKey = nullptr;
        for (const NumberKey& candidate : kNumberKeys) {
            if (candidate.name == key) {
                numberKey = &candidate;
            }
        }
        if (numberKey == nullptr && key != "depthLevelsChunks") {
            return fail("unknown key '" + std::string(key) + "'");
        }
        if (value.empty()) {
            return fail("empty value for '" + std::string(key) + "'");
        }
        if (numberKey != nullptr) {
            const auto number = parseNumber(value);
            if (!number) {
                return fail("bad number '" + std::string(value) + "' for '" + std::string(key) + "'");
            }
            config.*(numberKey->field) = *number;
        } else {
            auto levels = parseNumberList(value);
            if (!levels) {
                return fail("bad number list '" + std::string(value) + "' for '" + std::string(key) + "'");
            }
            config.depthLevelsChunks = std::move(*levels);
        }
    }
    return std::nullopt;
}

std::optional<std::string> loadJitterConfig(const std::string& path, JitterConfig& config) {
    std::ifstream file(path);
    if (!file) {
        return path + ": cannot open file";
    }
    return parseJitterConfig(file, path, config);
}
