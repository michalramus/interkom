#pragma once

#include "config/ServerConfigFile.hpp"
#include "mix/Routing.hpp"
#include "state/StateDb.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// One command-line client: `<id>=<ip>:<port>:<ssrc>`.
struct ClientSpec {
    std::string clientId;
    std::string address; // where the server sends this client's mix
    std::uint16_t port = 0;
    std::uint32_t ssrc = 0; // SSRC of the audio this client sends
};

struct ClientSpecResult {
    std::optional<ClientSpec> spec;
    std::optional<std::string> error;
};

// Splits the last two colons off, so an IPv6 address keeps its own.
ClientSpecResult parseClientSpec(std::string_view text);

// The first problem: no clients, unknown id, duplicate id or duplicate SSRC.
std::optional<std::string> validateClientSpecs(const ServerSettings& settings, const std::vector<ClientSpec>& specs);

// Routing of the listed clients from the config groups and the state.
Routing buildRouting(const ServerSettings& settings, const StateDb& stateDb, const std::vector<std::string>& clientIds);
