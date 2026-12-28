#include "control/SessionRegistry.hpp"

#include "config/ConfigCommon.hpp"

#include <utility>

namespace control {

namespace {

// A uint from the protocol grammar: decimal, no sign, no leading zeros, fits uint32.
std::optional<std::uint32_t> parseUint(const std::string& text) {
    if (text.empty() || text.size() > 10 || (text.size() > 1 && text[0] == '0')) return std::nullopt;
    std::uint64_t value = 0;
    for (char letter : text) {
        if (letter < '0' || letter > '9') return std::nullopt;
        value = value * 10 + static_cast<std::uint64_t>(letter - '0');
    }
    if (value > 0xFFFFFFFFull) return std::nullopt;
    return static_cast<std::uint32_t>(value);
}

std::optional<ClientType> parseClientType(const std::string& text) {
    if (text == "desktop") return ClientType::Desktop;
    if (text == "hardware") return ClientType::Hardware;
    if (text == "web") return ClientType::Web;
    return std::nullopt;
}

std::optional<LinkType> parseLinkType(const std::string& text) {
    if (text == "ethernet") return LinkType::Ethernet;
    if (text == "wifi") return LinkType::Wifi;
    return std::nullopt;
}

RegisterParseResult makeParseFailure(std::string message) {
    RegisterParseResult result;
    result.errorMessage = std::move(message);
    return result;
}

} // namespace

RegisterParseResult parseRegisterArgs(const protocol::Frame& request) {
    for (const char* key : {"type", "clientId", "ssrc", "link", "appVersion", "instance"}) {
        if (request.getArg(key) == nullptr) return makeParseFailure(std::string("missing ") + key);
    }
    RegisterRequest parsedRequest;

    std::optional<ClientType> clientType = parseClientType(*request.getArg("type"));
    if (!clientType) return makeParseFailure("bad type");
    parsedRequest.type = *clientType;

    const std::string& clientId = *request.getArg("clientId");
    if (!isUuid(clientId) || toLowerAscii(clientId) != clientId) return makeParseFailure("bad clientId");
    parsedRequest.clientId = clientId;

    if (const std::string* rtpPortText = request.getArg("rtpPort")) {
        std::optional<std::uint32_t> rtpPort = parseUint(*rtpPortText);
        if (!rtpPort || *rtpPort == 0 || *rtpPort > 65535) return makeParseFailure("bad rtpPort");
        parsedRequest.rtpPort = static_cast<std::uint16_t>(*rtpPort);
    }

    std::optional<std::uint32_t> ssrc = parseUint(*request.getArg("ssrc"));
    if (!ssrc || *ssrc == 0) return makeParseFailure("bad ssrc");
    parsedRequest.ssrc = *ssrc;

    std::optional<LinkType> linkType = parseLinkType(*request.getArg("link"));
    if (!linkType) return makeParseFailure("bad link");
    parsedRequest.link = *linkType;

    parsedRequest.appVersion = *request.getArg("appVersion");
    parsedRequest.instance = *request.getArg("instance");
    if (parsedRequest.instance.empty()) return makeParseFailure("empty instance");

    RegisterParseResult result;
    result.request = std::move(parsedRequest);
    return result;
}

SessionRegistry::SessionRegistry(std::chrono::seconds sessionTimeout, KnownClientPredicate isKnownClient)
    : sessionTimeout_(sessionTimeout), isKnownClient_(std::move(isKnownClient)) {}

RegisterOutcome SessionRegistry::registerClient(ConnectionId connectionId,
                                                const RegisterRequest& request,
                                                const std::string& peerAddress,
                                                SteadyTime now) {
    RegisterOutcome outcome;
    for (const auto& [clientId, session] : sessionsByClient_) {
        if (clientId != request.clientId && session.ssrc == request.ssrc) {
            outcome.responseCode = code::kConflict;
            return outcome;
        }
    }

    auto replacedIt = sessionsByClient_.find(request.clientId);
    if (replacedIt != sessionsByClient_.end()) {
        outcome.replacedSession = replacedIt->second;
        if (replacedIt->second.connectionId) clientByConnection_.erase(*replacedIt->second.connectionId);
        sessionsByClient_.erase(replacedIt);
    }

    // This connection may have held another client's session; that one stays, unbound.
    auto boundIt = clientByConnection_.find(connectionId);
    if (boundIt != clientByConnection_.end()) {
        sessionsByClient_.at(boundIt->second).connectionId.reset();
        clientByConnection_.erase(boundIt);
    }

    ClientFrameIds& frameIds = frameIdsByClient_[request.clientId];
    if (frameIds.instance != request.instance) {
        outcome.isInstanceChanged = !frameIds.instance.empty();
        frameIds.instance = request.instance;
        frameIds.highestByKindAndGroup.clear();
    }

    Session session;
    session.clientId = request.clientId;
    session.connectionId = connectionId;
    session.peerAddress = peerAddress;
    session.type = request.type;
    session.rtpPort = request.rtpPort;
    session.ssrc = request.ssrc;
    session.link = request.link;
    session.appVersion = request.appVersion;
    session.instance = request.instance;
    session.isKnown = isKnownClient_ ? isKnownClient_(request.clientId) : false;
    session.lastPingTime = now;
    session.sessionNumber = nextSessionNumber_++;
    sessionsByClient_[request.clientId] = session;
    clientByConnection_[connectionId] = request.clientId;
    outcome.session = std::move(session);
    return outcome;
}

std::uint32_t SessionRegistry::pingClient(ConnectionId connectionId, const std::string& clientId, SteadyTime now) {
    auto boundIt = clientByConnection_.find(connectionId);
    if (boundIt == clientByConnection_.end() || boundIt->second != clientId) return code::kNoSession;
    sessionsByClient_.at(clientId).lastPingTime = now;
    return protocol::code::kOk;
}

std::optional<Session> SessionRegistry::endSession(ConnectionId connectionId, const std::string& clientId) {
    auto boundIt = clientByConnection_.find(connectionId);
    if (boundIt == clientByConnection_.end() || boundIt->second != clientId) return std::nullopt;
    clientByConnection_.erase(boundIt);
    auto sessionIt = sessionsByClient_.find(clientId);
    Session endedSession = std::move(sessionIt->second);
    sessionsByClient_.erase(sessionIt);
    frameIdsByClient_.erase(clientId);
    return endedSession;
}

void SessionRegistry::detachConnection(ConnectionId connectionId) {
    auto boundIt = clientByConnection_.find(connectionId);
    if (boundIt == clientByConnection_.end()) return;
    sessionsByClient_.at(boundIt->second).connectionId.reset();
    clientByConnection_.erase(boundIt);
}

std::vector<Session> SessionRegistry::expireSessions(SteadyTime now) {
    std::vector<Session> expiredSessions;
    for (auto sessionIt = sessionsByClient_.begin(); sessionIt != sessionsByClient_.end();) {
        if (now - sessionIt->second.lastPingTime > sessionTimeout_) {
            if (sessionIt->second.connectionId) clientByConnection_.erase(*sessionIt->second.connectionId);
            frameIdsByClient_.erase(sessionIt->first);
            expiredSessions.push_back(std::move(sessionIt->second));
            sessionIt = sessionsByClient_.erase(sessionIt);
        } else {
            ++sessionIt;
        }
    }
    return expiredSessions;
}

SessionRegistry::KnownChanges SessionRegistry::refreshKnownFlags() {
    KnownChanges changes;
    for (auto& [clientId, session] : sessionsByClient_) {
        const bool isNowKnown = isKnownClient_(clientId);
        if (isNowKnown == session.isKnown) continue;
        session.isKnown = isNowKnown;
        (isNowKnown ? changes.becameKnown : changes.becameUnknown).push_back(session);
    }
    return changes;
}

std::vector<Session> SessionRegistry::getSessions() const {
    std::vector<Session> sessions;
    for (const auto& [clientId, session] : sessionsByClient_) sessions.push_back(session);
    return sessions;
}

const Session* SessionRegistry::findSession(const std::string& clientId) const {
    auto sessionIt = sessionsByClient_.find(clientId);
    return sessionIt == sessionsByClient_.end() ? nullptr : &sessionIt->second;
}

const Session* SessionRegistry::findSessionByConnection(ConnectionId connectionId) const {
    auto boundIt = clientByConnection_.find(connectionId);
    return boundIt == clientByConnection_.end() ? nullptr : findSession(boundIt->second);
}

std::optional<std::uint32_t> SessionRegistry::getHighestFrameId(const std::string& clientId,
                                                                StateKind kind,
                                                                const std::string& gid) const {
    auto clientIt = frameIdsByClient_.find(clientId);
    if (clientIt == frameIdsByClient_.end()) return std::nullopt;
    auto frameIdIt = clientIt->second.highestByKindAndGroup.find({kind, gid});
    if (frameIdIt == clientIt->second.highestByKindAndGroup.end()) return std::nullopt;
    return frameIdIt->second;
}

void SessionRegistry::setHighestFrameId(const std::string& clientId, StateKind kind, const std::string& gid, std::uint32_t frameId) {
    frameIdsByClient_[clientId].highestByKindAndGroup[{kind, gid}] = frameId;
}

} // namespace control
