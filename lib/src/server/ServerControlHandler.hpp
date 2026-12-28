#pragma once

#include "control/ControlServer.hpp"
#include "control/ServerProtocol.hpp"
#include "server/ServerCommands.hpp"
#include "server/ServerCore.hpp"

#include <functional>
#include <optional>
#include <utility>

// The session protocol, the state and talk commands, and the server's work on every control tick.
class ServerControlHandler : public control::ControlHandler {
public:
    // extraTick runs after session expiry and graph retries, e.g. for stats; may be empty.
    ServerControlHandler(control::ServerProtocol& protocol, ServerCore& core, ServerCommands& commands,
                         std::function<void()> extraTick = {})
        : protocol_(protocol), core_(core), commands_(commands), extraTick_(std::move(extraTick)) {}

    std::optional<protocol::Frame> onRequest(control::ConnectionId connectionId, const protocol::Frame& request) override {
        if (auto commandResponse = commands_.onRequest(connectionId, request)) return commandResponse;
        return protocol_.onRequest(connectionId, request);
    }
    void onDisconnected(control::ConnectionId connectionId) override { protocol_.onDisconnected(connectionId); }
    bool hasSession(control::ConnectionId connectionId) const override { return protocol_.hasSession(connectionId); }
    void onTick() override {
        protocol_.onTick();
        core_.retryPendingChanges();
        core_.updateListenerEndpoints();
        commands_.onTick();
        if (extraTick_) extraTick_();
    }

private:
    control::ServerProtocol& protocol_;
    ServerCore& core_;
    ServerCommands& commands_;
    std::function<void()> extraTick_;
};
