#pragma once

#include "control/ControlServer.hpp"
#include "control/SessionRegistry.hpp"
#include "protocol/Frame.hpp"

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace control {

enum class SessionEndReason { Bye, Timeout, Replaced };

using FrameArgs = std::vector<std::pair<std::string, std::string>>;

// Side effects of session changes, provided by the server (mix engine, state DB, config).
class ServerHooks {
public:
    virtual ~ServerHooks() = default;
    virtual void onSessionStarted(const Session& session) = 0;
    // The session is gone; its SSRC must no longer be mixed.
    virtual void onSessionEnded(const Session& session, SessionEndReason reason) = 0;
    // The client config keys of the REGISTER 0 response, after serverRtpPort and versions.
    virtual FrameArgs buildRegisterResponseArgs(const Session& session) = 0;
    virtual void onUnknownClient(const Session& session) = 0;
};

// Answers session commands using the registry and the hooks.
class ServerProtocol : public ControlHandler {
public:
    using ClockFunction = std::function<SteadyTime()>;

    ServerProtocol(ControlLink& link, SessionRegistry& registry, ServerHooks& hooks, std::uint16_t serverRtpPort, ClockFunction clock);

    std::optional<protocol::Frame> onRequest(ConnectionId connectionId, const protocol::Frame& request) override;
    void onDisconnected(ConnectionId connectionId) override;
    bool hasSession(ConnectionId connectionId) const override;
    // Ends sessions without PING for longer than the session timeout.
    void onTick() override;

private:
    protocol::Frame handleRegister(ConnectionId connectionId, const protocol::Frame& request);
    protocol::Frame handlePing(ConnectionId connectionId, const protocol::Frame& request);
    protocol::Frame handleBye(ConnectionId connectionId, const protocol::Frame& request);
    void closeSessionConnection(const Session& session);

    ControlLink& link_;
    SessionRegistry& registry_;
    ServerHooks& hooks_;
    std::uint16_t serverRtpPort_;
    ClockFunction clock_;
};

} // namespace control
