#pragma once

#include <atomic>
#include <charconv>
#include <cstdint>
#include <optional>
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
