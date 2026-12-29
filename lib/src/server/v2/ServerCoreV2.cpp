#include "server/v2/ServerCoreV2.hpp"

#include <iostream>
#include <random>
#include <utility>

namespace v2 {

namespace {

ServerCoreV2Options fillDefaultOptions(ServerCoreV2Options options) {
    if (!options.makeRandomNumber) {
        options.makeRandomNumber = [generator = std::mt19937{std::random_device{}()}]() mutable {
            return static_cast<std::uint32_t>(generator());
        };
    }
    if (!options.writeLog) {
        options.writeLog = [](const std::string& line) { std::cout << line << std::endl; };
    }
    return options;
}

// The IP of the session's UDP peer address with this port; empty for a WebSocket peer.
std::optional<UdpEndpoint> getPeerEndpoint(const SessionV2& session, std::uint16_t port) {
    const auto* peerEndpoint = std::get_if<asio::ip::udp::endpoint>(&session.peer);
    if (peerEndpoint == nullptr) return std::nullopt;
    return resolveEndpoint(peerEndpoint->address().to_string(), port);
}

std::string getPeerIp(const SessionV2& session) {
    const auto* peerEndpoint = std::get_if<asio::ip::udp::endpoint>(&session.peer);
    return peerEndpoint == nullptr ? control::describePeer(session.peer) : peerEndpoint->address().to_string();
}

} // namespace

ServerCoreV2::ServerCoreV2(const ServerSettings& settings, AudioGraph& audioGraph, ServerCoreV2Options options)
    : settings_(settings), audioGraph_(audioGraph), options_(fillDefaultOptions(std::move(options))) {}

void ServerCoreV2::applySessions(const std::vector<SessionV2>& sessions, const Routing& routing) {
    std::map<std::string, SessionV2> nextSessions;
    for (const SessionV2& session : sessions) {
        if (session.isKnown && control::isUdpPeer(session.peer)) nextSessions[session.key.clientId] = session;
    }
    for (const auto& [clientId, session] : wantedSessions_) {
        const auto nextIt = nextSessions.find(clientId);
        if (nextIt == nextSessions.end() || nextIt->second.generation != session.generation) clearClientBookkeeping(clientId);
    }
    wantedSessions_ = std::move(nextSessions);
    wantedRouting_ = routing;
    applyChanges();
}

void ServerCoreV2::onTick() {
    if (hasPendingChanges_) applyChanges();
    updateListenerEndpoints();
}

void ServerCoreV2::clearClientBookkeeping(const std::string& clientId) {
    loggedRejectedGenerations_.erase(clientId);
    loggedSourceFailureGenerations_.erase(clientId);
    loggedSourceRemovalFailureGenerations_.erase(clientId);
    loggedListenerFailureGenerations_.erase(clientId);
}

void ServerCoreV2::logGraphFailure(std::map<std::string, std::uint64_t>& loggedGenerations, const std::string& clientId,
                                   std::uint64_t generation, const char* what) {
    const auto loggedIt = loggedGenerations.find(clientId);
    if (loggedIt != loggedGenerations.end() && loggedIt->second == generation) return;
    loggedGenerations[clientId] = generation;
    options_.writeLog("client " + clientId + ": cannot " + what + " (refused by the audio graph)");
}

void ServerCoreV2::updateListenerEndpoints() {
    for (const auto& [clientId, session] : wantedSessions_) {
        if (!appliedListenerGenerations_.contains(clientId) || !isAppliedSourceCurrent(clientId, session.generation)) continue;
        const auto loggedIt = loggedRejectedGenerations_.find(clientId);
        const bool isRejectedLogged = loggedIt != loggedRejectedGenerations_.end() && loggedIt->second == session.generation;
        if (!isRejectedLogged) {
            if (const auto rejectedEndpoint = audioGraph_.getRejectedSourceEndpoint(clientId)) {
                loggedRejectedGenerations_[clientId] = session.generation;
                options_.writeLog("client " + clientId + ": RTP from " + formatEndpoint(*rejectedEndpoint) + " rejected, expected " +
                                  getPeerIp(session));
            }
        }
        if (session.rtpPort) continue;
        const std::optional<UdpEndpoint> sourceEndpoint = audioGraph_.getSourceEndpoint(clientId);
        if (!sourceEndpoint) continue;
        const auto knownIt = listenerEndpoints_.find(clientId);
        if (knownIt != listenerEndpoints_.end() && isSameEndpoint(knownIt->second, *sourceEndpoint)) continue;
        const std::optional<UdpEndpoint> peerEndpoint = getPeerEndpoint(session, 0);
        if (!peerEndpoint || !isSameAddress(*peerEndpoint, *sourceEndpoint)) continue;
        if (audioGraph_.setListenerEndpoint(clientId, *sourceEndpoint)) {
            listenerEndpoints_[clientId] = *sourceEndpoint;
            options_.writeLog("client " + clientId + " rtp from " + formatEndpoint(*sourceEndpoint));
        }
    }
}

bool ServerCoreV2::isAppliedSourceCurrent(const std::string& clientId, std::uint64_t generation) const {
    const auto sourceIt = appliedSourceGenerations_.find(clientId);
    return sourceIt != appliedSourceGenerations_.end() && sourceIt->second == generation;
}

std::optional<UdpEndpoint> ServerCoreV2::getListenerEndpoint(const std::string& clientId) const {
    const auto endpointIt = listenerEndpoints_.find(clientId);
    return endpointIt == listenerEndpoints_.end() ? std::nullopt : std::optional<UdpEndpoint>(endpointIt->second);
}

std::vector<std::string> ServerCoreV2::getSessionClientIds() const {
    std::vector<std::string> clientIds;
    for (const auto& [clientId, session] : wantedSessions_) clientIds.push_back(clientId);
    return clientIds;
}

JitterConfig ServerCoreV2::getSessionJitter(const SessionV2& session) const {
    return resolveClientConfig(settings_, session.key.clientId, session.link).jitter;
}

std::uint32_t ServerCoreV2::makeUniqueServerSsrc() {
    const auto isTaken = [this](std::uint32_t ssrc) {
        for (const auto& [clientId, session] : wantedSessions_) {
            if (session.ssrc == ssrc) return true;
        }
        for (const auto& [clientId, listenerSsrc] : listenerServerSsrcs_) {
            if (listenerSsrc == ssrc) return true;
        }
        return false;
    };
    std::uint32_t serverSsrc = 0;
    while (serverSsrc == 0 || isTaken(serverSsrc)) serverSsrc = options_.makeRandomNumber();
    return serverSsrc;
}

void ServerCoreV2::applyChanges() {
    bool isComplete = true;
    const auto isOutdated = [this](const std::string& clientId, std::uint64_t generation) {
        const auto wantedIt = wantedSessions_.find(clientId);
        return wantedIt == wantedSessions_.end() || wantedIt->second.generation != generation;
    };
    for (auto listenerIt = appliedListenerGenerations_.begin(); listenerIt != appliedListenerGenerations_.end();) {
        if (isOutdated(listenerIt->first, listenerIt->second)) {
            audioGraph_.removeListener(listenerIt->first);
            listenerServerSsrcs_.erase(listenerIt->first);
            listenerEndpoints_.erase(listenerIt->first);
            appliedOutputDsps_.erase(listenerIt->first);
            listenerIt = appliedListenerGenerations_.erase(listenerIt);
        } else {
            ++listenerIt;
        }
    }
    for (auto sourceIt = appliedSourceGenerations_.begin(); sourceIt != appliedSourceGenerations_.end();) {
        if (!isOutdated(sourceIt->first, sourceIt->second)) {
            ++sourceIt;
            continue;
        }
        if (audioGraph_.removeSource(sourceIt->first)) {
            appliedJitterConfigs_.erase(sourceIt->first);
            appliedInputDsps_.erase(sourceIt->first);
            sourceIt = appliedSourceGenerations_.erase(sourceIt);
        } else {
            const auto wantedIt = wantedSessions_.find(sourceIt->first);
            if (wantedIt != wantedSessions_.end()) {
                logGraphFailure(loggedSourceRemovalFailureGenerations_, sourceIt->first, wantedIt->second.generation, "remove old source");
            }
            isComplete = false;
            ++sourceIt;
        }
    }
    // Changed jitter re-creates the source, changed DSP is updated in place.
    for (const auto& [clientId, session] : wantedSessions_) {
        if (isAppliedSourceCurrent(clientId, session.generation)) {
            if (appliedJitterConfigs_.at(clientId) != getSessionJitter(session)) {
                if (audioGraph_.removeSource(clientId)) {
                    appliedSourceGenerations_.erase(clientId);
                } else {
                    isComplete = false;
                }
            } else if (const InputDspConfig wantedDsp = resolveClientDsp(settings_, clientId); appliedInputDsps_.at(clientId) != wantedDsp) {
                if (audioGraph_.updateDsp(clientId, wantedDsp)) {
                    appliedInputDsps_[clientId] = wantedDsp;
                } else {
                    isComplete = false;
                }
            }
        }
        const auto outputIt = appliedOutputDsps_.find(clientId);
        if (outputIt != appliedOutputDsps_.end() && outputIt->second != settings_.dsp.output) {
            if (audioGraph_.updateOutputDsp(clientId, settings_.dsp.output)) {
                outputIt->second = settings_.dsp.output;
            } else {
                isComplete = false;
            }
        }
    }
    for (const auto& [clientId, session] : wantedSessions_) {
        const bool hasSource = isAppliedSourceCurrent(clientId, session.generation);
        const bool hasListener = appliedListenerGenerations_.contains(clientId);
        if (hasSource && hasListener) continue;
        const std::optional<UdpEndpoint> peerEndpoint = getPeerEndpoint(session, session.rtpPort.value_or(0));
        if (!peerEndpoint) continue;
        // The source of an outdated generation is still waiting for its removal.
        const bool isOldSourcePending = !hasSource && appliedSourceGenerations_.contains(clientId);
        if (!hasSource && !isOldSourcePending) {
            const JitterConfig jitterConfig = getSessionJitter(session);
            const InputDspConfig inputDsp = resolveClientDsp(settings_, clientId);
            if (audioGraph_.addSource(clientId, session.ssrc, jitterConfig, inputDsp, *peerEndpoint)) {
                appliedSourceGenerations_[clientId] = session.generation;
                appliedJitterConfigs_[clientId] = jitterConfig;
                appliedInputDsps_[clientId] = inputDsp;
            } else {
                logGraphFailure(loggedSourceFailureGenerations_, clientId, session.generation, "add source");
                isComplete = false;
            }
        }
        if (!hasListener) {
            // A learned port is set once the client's first packet comes in.
            const std::optional<UdpEndpoint> listenerEndpoint = session.rtpPort ? peerEndpoint : std::optional<UdpEndpoint>{};
            const std::uint32_t serverSsrc = makeUniqueServerSsrc();
            if (audioGraph_.addListener(clientId, listenerEndpoint, serverSsrc, settings_.dsp.output)) {
                appliedListenerGenerations_[clientId] = session.generation;
                appliedOutputDsps_[clientId] = settings_.dsp.output;
                listenerServerSsrcs_[clientId] = serverSsrc;
                if (listenerEndpoint) listenerEndpoints_[clientId] = *listenerEndpoint;
            } else {
                logGraphFailure(loggedListenerFailureGenerations_, clientId, session.generation, "add listener");
                isComplete = false;
            }
        }
    }
    bool isRoutingApplied = true;
    if (wantedRouting_ && wantedRouting_ != appliedRouting_) {
        isRoutingApplied = audioGraph_.applyRouting(*wantedRouting_);
        if (isRoutingApplied) appliedRouting_ = wantedRouting_;
    }
    hasPendingChanges_ = !isComplete || !isRoutingApplied;
}

} // namespace v2
