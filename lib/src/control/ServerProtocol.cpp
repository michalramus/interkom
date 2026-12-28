#include "control/ServerProtocol.hpp"

#include <string>
#include <utility>

namespace control {

namespace {

constexpr const char* kNoSessionMessage = "no session for this connection";

protocol::Frame makeErrorReply(const protocol::Frame& request, std::uint32_t responseCode, std::string message) {
    protocol::Frame response = protocol::makeResponse(request, responseCode);
    response.args.emplace_back("error", std::move(message));
    return response;
}

} // namespace

ServerProtocol::ServerProtocol(ControlLink& link, SessionRegistry& registry, ServerHooks& hooks, std::uint16_t serverRtpPort, ClockFunction clock)
    : link_(link), registry_(registry), hooks_(hooks), serverRtpPort_(serverRtpPort), clock_(std::move(clock)) {}

std::optional<protocol::Frame> ServerProtocol::onRequest(ConnectionId connectionId, const protocol::Frame& request) {
    if (request.commandClass == 1 && request.commandId == 1) return handleRegister(connectionId, request);
    if (request.commandClass == 1 && request.commandId == 2) return handlePing(connectionId, request);
    if (request.commandClass == 1 && request.commandId == 3) return handleBye(connectionId, request);
    return makeErrorReply(request, protocol::code::kUnknownCommand, "not implemented");
}

void ServerProtocol::onDisconnected(ConnectionId connectionId) {
    registry_.detachConnection(connectionId);
}

bool ServerProtocol::hasSession(ConnectionId connectionId) const {
    return registry_.findSessionByConnection(connectionId) != nullptr;
}

void ServerProtocol::onTick() {
    for (const Session& expiredSession : registry_.expireSessions(clock_())) {
        hooks_.onSessionEnded(expiredSession, SessionEndReason::Timeout);
        closeSessionConnection(expiredSession);
    }
}

protocol::Frame ServerProtocol::handleRegister(ConnectionId connectionId, const protocol::Frame& request) {
    RegisterParseResult parsed = parseRegisterArgs(request);
    if (!parsed.request) return makeErrorReply(request, code::kInvalidArgument, parsed.errorMessage);

    RegisterOutcome outcome = registry_.registerClient(connectionId, *parsed.request, link_.getPeerAddress(connectionId), clock_());
    if (outcome.responseCode == code::kConflict) return makeErrorReply(request, code::kConflict, "ssrc in use");

    if (outcome.replacedSession) {
        hooks_.onSessionEnded(*outcome.replacedSession, SessionEndReason::Replaced);
        if (outcome.replacedSession->connectionId != connectionId) closeSessionConnection(*outcome.replacedSession);
    }
    hooks_.onSessionStarted(*outcome.session);
    if (!outcome.session->isKnown) hooks_.onUnknownClient(*outcome.session);

    protocol::Frame response = protocol::makeResponse(request, protocol::code::kOk);
    response.args.emplace_back("serverRtpPort", std::to_string(serverRtpPort_));
    response.args.emplace_back("versions", std::to_string(protocol::kProtocolVersion));
    for (auto& arg : hooks_.buildRegisterResponseArgs(*outcome.session)) response.args.push_back(std::move(arg));
    return response;
}

protocol::Frame ServerProtocol::handlePing(ConnectionId connectionId, const protocol::Frame& request) {
    if (registry_.findSessionByConnection(connectionId) == nullptr) return makeErrorReply(request, code::kNoSession, kNoSessionMessage);
    const std::string* clientId = request.getArg("clientId");
    if (clientId == nullptr) return makeErrorReply(request, code::kInvalidArgument, "missing clientId");
    std::uint32_t responseCode = registry_.pingClient(connectionId, *clientId, clock_());
    if (responseCode != protocol::code::kOk) return makeErrorReply(request, responseCode, kNoSessionMessage);
    return protocol::makeResponse(request, protocol::code::kOk);
}

protocol::Frame ServerProtocol::handleBye(ConnectionId connectionId, const protocol::Frame& request) {
    if (registry_.findSessionByConnection(connectionId) == nullptr) return makeErrorReply(request, code::kNoSession, kNoSessionMessage);
    const std::string* clientId = request.getArg("clientId");
    if (clientId == nullptr) return makeErrorReply(request, code::kInvalidArgument, "missing clientId");
    std::optional<Session> endedSession = registry_.endSession(connectionId, *clientId);
    if (!endedSession) return makeErrorReply(request, code::kNoSession, kNoSessionMessage);
    hooks_.onSessionEnded(*endedSession, SessionEndReason::Bye);
    return protocol::makeResponse(request, protocol::code::kOk);
}

void ServerProtocol::closeSessionConnection(const Session& session) {
    if (session.connectionId) link_.closeConnection(*session.connectionId);
}

} // namespace control
