#pragma once

#include "control/ControlServer.hpp"
#include "control/ServerProtocol.hpp"
#include "server/ServerCore.hpp"

#include <functional>
#include <optional>
#include <utility>

// The session protocol plus the server's work on every control tick.
class ServerControlHandler : public control::ControlHandler {
public:
    // extraTick runs after session expiry and graph retries, e.g. for stats; may be empty.
    ServerControlHandler(control::ServerProtocol& protocol, ServerCore& core, std::function<void()> extraTick = {})
        : protocol_(protocol), core_(core), extraTick_(std::move(extraTick)) {}

    std::optional<protocol::Frame> onRequest(control::ConnectionId connectionId, const protocol::Frame& request) override {
        return protocol_.onRequest(connectionId, request);
    }
    void onDisconnected(control::ConnectionId connectionId) override { protocol_.onDisconnected(connectionId); }
    bool hasSession(control::ConnectionId connectionId) const override { return protocol_.hasSession(connectionId); }
    void onTick() override {
        protocol_.onTick();
        core_.retryPendingChanges();
        if (extraTick_) extraTick_();
    }

private:
    control::ServerProtocol& protocol_;
    ServerCore& core_;
    std::function<void()> extraTick_;
};
