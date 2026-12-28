#pragma once

#include <atomic>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

// Command-line helpers shared by the client and server mains.

inline std::atomic_bool g_quit{false};

// Signal handler: asks the main loop to stop.
inline void on_signal(int /*sig*/) {
    g_quit.store(true, std::memory_order_relaxed);
}

// 1..65535, the whole string, or nothing.
inline std::optional<std::uint16_t> parse_port(std::string_view text) {
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value == 0 || value > 65535) {
        return std::nullopt;
    }
    return static_cast<std::uint16_t>(value);
}

// Takes a leading "<flag> <value>" off the arguments (argv[0] stays) and returns the value.
// Nothing if the flag is not first; an empty value if the flag has none.
inline std::optional<std::string> takeLeadingFlag(int& argc, char**& argv, std::string_view flag) {
    if (argc < 2 || std::string_view{argv[1]} != flag) {
        return std::nullopt;
    }
    if (argc < 3) {
        return std::string{};
    }
    const std::string value = argv[2];
    argv[2] = argv[0];
    argv += 2;
    argc -= 2;
    return value;
}
