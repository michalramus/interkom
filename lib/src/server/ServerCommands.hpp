#pragma once

#include "config/ServerConfigFile.hpp"
#include "control/ControlServer.hpp"
#include "control/SessionRegistry.hpp"
#include "protocol/Frame.hpp"
#include "server/ServerCore.hpp"
#include "state/StateDb.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

// Server side of the audio state and talk commands. Control thread only.
class ServerCommands {
public:
    using ClockFunction = std::function<control::SteadyTime()>;
    using LogFunction = std::function<void(const std::string& line)>;

    ServerCommands(control::ControlLink& link, control::SessionRegistry& registry, const ServerSettings& settings,
                   StateDb& stateDb, ServerCore& core, ClockFunction clock, LogFunction writeLog = {});

    // The response to a command of class 2 or 4, or nothing when the request is not one of them.
    std::optional<protocol::Frame> onRequest(control::ConnectionId connectionId, const protocol::Frame& request);

private:
    protocol::Frame handleStateCommand(control::ConnectionId connectionId, const protocol::Frame& request,
                                       control::StateKind kind, bool value);
    // The client's groups in config order.
    std::vector<std::string> getMemberGroupIds(const std::string& clientId) const;
    // A response carrying the client's state of this kind for all its groups.
    protocol::Frame makeStateResponse(const protocol::Frame& request, std::uint32_t responseCode, const std::string& clientId,
                                      control::StateKind kind, const std::string& errorMessage = {}) const;

    control::SessionRegistry& registry_;
    const ServerSettings& settings_;
    StateDb& stateDb_;
    ServerCore& core_;
    ClockFunction clock_;
    LogFunction writeLog_;
};
