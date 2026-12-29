#pragma once

#include "audio/AudioConfig.hpp"
#include "jitter/JitterBuffer.hpp"
#include "protocol/Frame.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// One group this client is a member of, with its state in that group.
struct ClientGroupState {
    std::string id;
    std::string name;
    bool isMuted = false;
    bool isDeaf = false;
    std::uint32_t volume = 100; // percent

    bool operator==(const ClientGroupState& other) const = default;
};

// Another known client, a target for SEND-TO and ALARM.
struct ClientPeer {
    std::string id;
    std::string name;

    bool operator==(const ClientPeer& other) const = default;
};

// The config the server resolved for this client, from REGISTER or CONF-CHG.
struct ClientEffectiveConfig {
    bool isKnown = false;
    std::string name;
    AudioConfig audio;
    JitterConfig jitter;
    std::uint32_t pingIntervalMs = 1000;
    std::vector<ClientGroupState> groups; // display order
    std::vector<ClientPeer> clients;
};

// Reads the client config keys of a frame; a missing or invalid key keeps its default.
ClientEffectiveConfig parseClientConfig(const protocol::Frame& frame);

// The first problem of the audio and jitter settings, or nothing if they are usable.
std::optional<std::string> validateClientConfig(const ClientEffectiveConfig& config);

// The mute or deaf flag of each listed group in a mute/deaf response, in `groups` order.
struct GroupFlag {
    std::string groupId;
    bool isSet = false;
};
// Reads `groups` and `groups.<gid>.<flagName>`; groups without a valid flag are left out.
std::vector<GroupFlag> parseGroupFlags(const protocol::Frame& frame, std::string_view flagName);

// A decimal uint32 without sign or leading zeros, or nothing.
std::optional<std::uint32_t> parseUint(std::string_view text);
// `0` or `1`, or nothing.
std::optional<bool> parseFlag(std::string_view text);
