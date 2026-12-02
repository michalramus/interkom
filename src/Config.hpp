#pragma once

#include "audio/AudioConfig.hpp"
#include "jitter/JitterBuffer.hpp"

#include <chrono>
#include <optional>
#include <string>

// Every runtime setting, with today's behaviour as the default. Each main
// builds one at startup, validates it, and hands the parts to the components.
// Structural limits (kMaxFrames, kHistory, Mixer::kMaxInputs) stay compile-time.
struct ClientConfig {
    AudioConfig audio;
    DeviceConfig device;
    JitterConfig jitter;
    std::string bindAddress = "0.0.0.0";
    std::chrono::seconds statsInterval{1};
    int rtPriorityOffset = 10;
};

struct ServerConfig {
    AudioConfig audio;
    JitterConfig jitter;
    std::string bindAddress = "0.0.0.0";
    std::chrono::seconds statsInterval{1};
    int rtPriorityOffset = 10;
};

// Each returns the first problem found, or nothing if the config is usable.
std::optional<std::string> validate(const AudioConfig& config);
std::optional<std::string> validate(const DeviceConfig& config);
std::optional<std::string> validate(const JitterConfig& config);
std::optional<std::string> validate(const ClientConfig& config);
std::optional<std::string> validate(const ServerConfig& config);
