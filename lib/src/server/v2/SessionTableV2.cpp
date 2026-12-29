#include "server/v2/SessionTableV2.hpp"

#include <algorithm>

namespace v2 {

namespace {

// The IP of a peer; a WebSocket peer has none.
std::optional<asio::ip::address> getPeerAddress(const control::PeerRef& peer) {
    if (const auto* endpoint = std::get_if<asio::ip::udp::endpoint>(&peer)) return endpoint->address();
    return std::nullopt;
}

} // namespace

RegisterOutcome SessionTableV2::registerSession(SessionV2 session, control::SteadyTime now) {
    RegisterOutcome outcome;
    const std::string clientId = session.key.clientId;
    outcome.isSsrcConflict = std::ranges::any_of(sessionsByClientId_, [&](const auto& clientAndSession) {
        return clientAndSession.first != clientId && clientAndSession.second.ssrc == session.ssrc;
    });
    if (outcome.isSsrcConflict) return outcome;
    for (auto sessionIt = sessionsByClientId_.begin(); sessionIt != sessionsByClientId_.end();) {
        bool isReplaced = sessionIt->first == clientId || sessionIt->second.peer == session.peer;
        if (!isReplaced) {
            ++sessionIt;
            continue;
        }
        outcome.endedSessions.push_back(std::move(sessionIt->second));
        sessionIt = sessionsByClientId_.erase(sessionIt);
    }
    auto [memoryIt, isFirstRegister] = memoriesByClientId_.try_emplace(clientId);
    outcome.isNewInstance = isFirstRegister || memoryIt->second.instance != session.key.instance;
    if (outcome.isNewInstance) {
        memoryIt->second = ClientMemory{};
        memoryIt->second.instance = session.key.instance;
    }
    session.generation = nextGeneration_++;
    session.lastControlTime = now;
    sessionsByClientId_.emplace(clientId, std::move(session));
    return outcome;
}

const SessionV2* SessionTableV2::findSession(const control::SessionKey& key) const {
    auto sessionIt = sessionsByClientId_.find(key.clientId);
    return sessionIt != sessionsByClientId_.end() && sessionIt->second.key == key ? &sessionIt->second : nullptr;
}

SessionV2* SessionTableV2::findMutableSession(const control::SessionKey& key) {
    return const_cast<SessionV2*>(std::as_const(*this).findSession(key));
}

const SessionV2* SessionTableV2::findSessionByClientId(const std::string& clientId) const {
    auto sessionIt = sessionsByClientId_.find(clientId);
    return sessionIt == sessionsByClientId_.end() ? nullptr : &sessionIt->second;
}

const SessionV2* SessionTableV2::findSessionByName(const std::string& name) const {
    for (const auto& [clientId, session] : sessionsByClientId_) {
        if (session.isKnown && session.name == name) return &session;
    }
    return nullptr;
}

const SessionV2* SessionTableV2::touchSession(const control::SessionKey& key, const control::PeerRef& peer,
                                              std::uint32_t frameId, control::SteadyTime now) {
    SessionV2* session = findMutableSession(key);
    if (session == nullptr) return nullptr;
    session->lastControlTime = std::max(session->lastControlTime, now);
    if (frameId <= session->highestFrameId) return session;
    session->highestFrameId = frameId;
    if (session->peer != peer) {
        if (getPeerAddress(session->peer) != getPeerAddress(peer)) session->generation = nextGeneration_++;
        session->peer = peer;
    }
    return session;
}

std::optional<SessionV2> SessionTableV2::removeSession(const control::SessionKey& key) {
    if (findSession(key) == nullptr) return std::nullopt;
    auto sessionIt = sessionsByClientId_.find(key.clientId);
    SessionV2 removedSession = std::move(sessionIt->second);
    sessionsByClientId_.erase(sessionIt);
    return removedSession;
}

control::SteadyTime SessionTableV2::getLastActivity(const SessionV2& session, const LastRtpTimeFunction& getLastRtpTime) const {
    std::optional<control::SteadyTime> lastRtpTime = getLastRtpTime ? getLastRtpTime(session.key.clientId) : std::nullopt;
    return lastRtpTime ? std::max(*lastRtpTime, session.lastControlTime) : session.lastControlTime;
}

std::vector<SessionV2> SessionTableV2::removeExpired(control::SteadyTime now, std::chrono::milliseconds timeout,
                                                     const LastRtpTimeFunction& getLastRtpTime) {
    std::vector<SessionV2> expiredSessions;
    for (auto sessionIt = sessionsByClientId_.begin(); sessionIt != sessionsByClientId_.end();) {
        if (now - getLastActivity(sessionIt->second, getLastRtpTime) < timeout) {
            ++sessionIt;
            continue;
        }
        expiredSessions.push_back(std::move(sessionIt->second));
        sessionIt = sessionsByClientId_.erase(sessionIt);
    }
    return expiredSessions;
}

std::vector<SessionV2> SessionTableV2::removeAll() {
    std::vector<SessionV2> removedSessions = getSessions();
    sessionsByClientId_.clear();
    return removedSessions;
}

bool SessionTableV2::isOnline(const SessionV2& session, control::SteadyTime now, std::chrono::milliseconds onlineWindow,
                              const LastRtpTimeFunction& getLastRtpTime) const {
    return now - getLastActivity(session, getLastRtpTime) < onlineWindow;
}

std::vector<SessionV2> SessionTableV2::getSessions() const {
    std::vector<SessionV2> sessions;
    for (const auto& [clientId, session] : sessionsByClientId_) sessions.push_back(session);
    return sessions;
}

void SessionTableV2::setClientName(const std::string& clientId, std::string name) {
    auto sessionIt = sessionsByClientId_.find(clientId);
    if (sessionIt == sessionsByClientId_.end()) return;
    sessionIt->second.isKnown = !name.empty();
    sessionIt->second.name = std::move(name);
}

std::uint32_t SessionTableV2::getKeysRev(const std::string& clientId) const {
    auto memoryIt = memoriesByClientId_.find(clientId);
    return memoryIt == memoriesByClientId_.end() ? 1 : memoryIt->second.keysRev;
}

void SessionTableV2::increaseKeysRev(const std::string& clientId) {
    ++memoriesByClientId_[clientId].keysRev;
}

bool SessionTableV2::isFrameIdCurrent(const std::string& clientId, StateKind kind, const std::string& target,
                                      std::uint32_t frameId) const {
    auto memoryIt = memoriesByClientId_.find(clientId);
    if (memoryIt == memoriesByClientId_.end()) return true;
    const ClientMemory& memory = memoryIt->second;
    auto storedIt = memory.frameIds.find({kind, target});
    std::uint32_t storedFrameId = storedIt == memory.frameIds.end() ? 0 : storedIt->second;
    if (kind == StateKind::Talk) storedFrameId = std::max(storedFrameId, memory.talkAllFrameId);
    return frameId >= storedFrameId;
}

void SessionTableV2::storeFrameId(const std::string& clientId, StateKind kind, const std::string& target, std::uint32_t frameId) {
    memoriesByClientId_[clientId].frameIds[{kind, target}] = frameId;
}

void SessionTableV2::storeTalkAllFrameId(const std::string& clientId, std::uint32_t frameId) {
    memoriesByClientId_[clientId].talkAllFrameId = frameId;
}

} // namespace v2
