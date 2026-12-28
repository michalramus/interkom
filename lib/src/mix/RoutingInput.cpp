#include "mix/RoutingInput.hpp"

#include "cli.hpp"

#include <algorithm>
#include <charconv>
#include <set>
#include <system_error>

namespace {

ClientSpecResult makeError(std::string_view text, const std::string& reason) {
    return {std::nullopt, "bad client '" + std::string(text) + "': " + reason + " (want <id>=<ip>:<port>:<ssrc>)"};
}

std::optional<std::uint32_t> parseSsrc(std::string_view text) {
    std::uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

} // namespace

ClientSpecResult parseClientSpec(std::string_view text) {
    const std::string_view::size_type equals = text.find('=');
    if (equals == std::string_view::npos || equals == 0) {
        return makeError(text, "missing id");
    }
    const std::string_view endpoint = text.substr(equals + 1);
    const std::string_view::size_type secondColon = endpoint.rfind(':');
    if (secondColon == std::string_view::npos || secondColon == 0) {
        return makeError(text, "missing port and ssrc");
    }
    const std::string_view::size_type firstColon = endpoint.rfind(':', secondColon - 1);
    if (firstColon == std::string_view::npos || firstColon == 0) {
        return makeError(text, "missing address, port or ssrc");
    }
    const auto port = parse_port(endpoint.substr(firstColon + 1, secondColon - firstColon - 1));
    if (!port) {
        return makeError(text, "bad port");
    }
    const auto ssrc = parseSsrc(endpoint.substr(secondColon + 1));
    if (!ssrc) {
        return makeError(text, "bad ssrc");
    }
    if (*ssrc == 0) {
        return makeError(text, "ssrc 0 is not allowed");
    }
    return {ClientSpec{std::string(text.substr(0, equals)), std::string(endpoint.substr(0, firstColon)), *port, *ssrc},
            std::nullopt};
}

std::optional<std::string> validateClientSpecs(const ServerSettings& settings, const std::vector<ClientSpec>& specs) {
    if (specs.empty()) {
        return "no clients given";
    }
    std::set<std::string> seenIds;
    std::set<std::uint32_t> seenSsrcs;
    for (const ClientSpec& spec : specs) {
        if (settings.findClient(spec.clientId) == nullptr) {
            return "client '" + spec.clientId + "' is not in the server config";
        }
        if (!seenIds.insert(spec.clientId).second) {
            return "client '" + spec.clientId + "' is listed twice";
        }
        if (spec.ssrc == 0) {
            return "ssrc 0 is not allowed";
        }
        if (!seenSsrcs.insert(spec.ssrc).second) {
            return "ssrc " + std::to_string(spec.ssrc) + " is used twice";
        }
    }
    return std::nullopt;
}

Routing buildRouting(const ServerSettings& settings, const StateDb& stateDb, const std::vector<std::string>& clientIds) {
    std::vector<RoutingClient> routingClients;
    for (const std::string& clientId : clientIds) {
        RoutingClient routingClient;
        routingClient.clientId = clientId;
        for (const GroupEntry& group : settings.groups) {
            if (std::find(group.members.begin(), group.members.end(), clientId) != group.members.end()) {
                routingClient.groupIds.push_back(group.id);
                routingClient.groupStates[group.id] = stateDb.getGroupState(clientId, group.id);
            }
        }
        routingClients.push_back(std::move(routingClient));
    }
    return Routing(std::move(routingClients), {});
}
