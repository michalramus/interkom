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

// A leading "<flag> <file>" taken off the arguments; the error is set if the file is missing.
struct LeadingFlag {
    std::string value;
    std::optional<std::string> error;
};

// Takes a leading "<flag> <file>" off the arguments (argv[0] stays); nothing if the flag is not first.
inline std::optional<LeadingFlag> takeLeadingFlag(int& argc, char**& argv, std::string_view flag) {
    if (argc < 2 || std::string_view{argv[1]} != flag) {
        return std::nullopt;
    }
    if (argc < 3 || std::string_view{argv[2]}.empty()) {
        return LeadingFlag{"", std::string{flag} + " needs a file"};
    }
    LeadingFlag taken{argv[2], std::nullopt};
    argv[2] = argv[0];
    argv += 2;
    argc -= 2;
    return taken;
}
