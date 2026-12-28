#include "server/ServerCore.hpp"

#include "config/ConfigReader.hpp"
#include "mix/RoutingInput.hpp"

#include <algorithm>
#include <iostream>
#include <random>
#include <utility>

namespace {

const char* getLinkText(control::LinkType link) {
    return link == control::LinkType::Wifi ? "wifi" : "ethernet";
}

const char* getClientTypeText(control::ClientType type) {
    switch (type) {
    case control::ClientType::Hardware: return "hardware";
    case control::ClientType::Web: return "web";
    case control::ClientType::Desktop: break;
    }
    return "desktop";
}

const char* getFlagText(bool isSet) {
    return isSet ? "1" : "0";
}

// Comma-separated ids, as protocol lists are sent.
template <typename Item>
std::string joinIds(const std::vector<Item>& items) {
    std::string joinedIds;
    for (const Item& item : items) {
        joinedIds += (joinedIds.empty() ? "" : ",") + item.id;
    }
    return joinedIds;
}

ServerCoreOptions fillDefaultOptions(ServerCoreOptions options) {
    if (!options.makeRandomNumber) {
        options.makeRandomNumber = [generator = std::mt19937{std::random_device{}()}]() mutable {
            return static_cast<std::uint32_t>(generator());
        };
    }
    if (!options.getNow) {
        options.getNow = [] { return std::chrono::system_clock::now(); };
    }
    if (!options.writeLog) {
        options.writeLog = [](const std::string& line) { std::cout << line << "\n"; };
    }
    return options;
}

} // namespace

ServerCore::ServerCore(const ServerSettings& settings, StateDb& stateDb, AudioGraph& audioGraph, ServerCoreOptions options)
    : settings_(settings), stateDb_(stateDb), audioGraph_(audioGraph), options_(fillDefaultOptions(std::move(options))) {}

void ServerCore::onSessionStarted(const control::Session& session) {
    if (!session.isKnown) {
        return;
    }
    wantedClients_[session.clientId] = {session, nextGeneration_++};
    applyChanges();
}

void ServerCore::onSessionEnded(const control::Session& session, control::SessionEndReason) {
    wantedClients_.erase(session.clientId);
    clearClientBookkeeping(session.clientId);
    sendTosBySender_.erase(session.clientId);
    applyChanges();
}

control::FrameArgs ServerCore::buildRegisterResponseArgs(const control::Session& session) {
    return buildClientConfigArgs(session);
}

control::FrameArgs ServerCore::buildClientConfigArgs(const control::Session& session) {
    const EffectiveClientConfig clientConfig = resolveClientConfig(settings_, session.clientId, getLinkText(session.link));
    control::FrameArgs args{
        {"known", getFlagText(clientConfig.isKnown)},
        {"name", clientConfig.name},
        {"audio.sampleRate", std::to_string(clientConfig.audio.sampleRate)},
        {"audio.framesPerChunk", std::to_string(clientConfig.audio.framesPerChunk)},
        {"ping.intervalMs", std::to_string(clientConfig.pingIntervalMs)},
    };
    for (auto& [fieldName, fieldText] : getJitterFieldTexts(clientConfig.jitter)) {
        args.emplace_back("jitter." + fieldName, std::move(fieldText));
    }
    args.emplace_back("groups", joinIds(clientConfig.groups));
    for (const GroupInfo& group : clientConfig.groups) {
        const GroupState groupState = stateDb_.getGroupState(session.clientId, group.id);
        const std::string prefix = "groups." + group.id + ".";
        args.emplace_back(prefix + "name", group.name);
        args.emplace_back(prefix + "mute", getFlagText(groupState.mute));
        args.emplace_back(prefix + "deaf", getFlagText(groupState.deaf));
        args.emplace_back(prefix + "volume", std::to_string(groupState.volume));
    }
    args.emplace_back("clients", joinIds(clientConfig.clients));
    for (const ClientInfo& client : clientConfig.clients) {
        args.emplace_back("clients." + client.id + ".name", client.name);
    }
    return args;
}

void ServerCore::onUnknownClient(const control::Session& session) {
    const char* linkText = getLinkText(session.link);
    const char* typeText = getClientTypeText(session.type);
    options_.writeLog("unknown client " + session.clientId + " from " + session.peerAddress + " (" + linkText + ", " +
                      typeText + ")");
    if (const auto error = stateDb_.recordUnknownClient(session.clientId, linkText, typeText, options_.getNow())) {
        options_.writeLog("state: " + *error);
    }
}

void ServerCore::onSettingsReloaded(const std::vector<control::Session>& becameKnown,
                                    const std::vector<control::Session>& becameUnknown) {
    for (const control::Session& session : becameUnknown) {
        onSessionEnded(session, control::SessionEndReason::Replaced);
    }
    for (const control::Session& session : becameKnown) {
        clearClientBookkeeping(session.clientId);
        wantedClients_[session.clientId] = {session, nextGeneration_++};
    }
    std::erase_if(sendTosBySender_, [this](const auto& senderAndSendTo) {
        const RoutingSendTo& sendTo = senderAndSendTo.second;
        const bool isTargetClientGone = sendTo.targetClientId && settings_.findClient(*sendTo.targetClientId) == nullptr;
        const bool isTargetGroupGone =
            sendTo.targetGroupId && std::ranges::none_of(settings_.groups, [&](const GroupEntry& group) {
                return group.id == *sendTo.targetGroupId;
            });
        return isTargetClientGone || isTargetGroupGone;
    });
    applyChanges();
}

void ServerCore::clearClientBookkeeping(const std::string& clientId) {
    failedClientGenerations_.erase(clientId);
    loggedRejectedGenerations_.erase(clientId);
    loggedSourceFailureGenerations_.erase(clientId);
    loggedListenerFailureGenerations_.erase(clientId);
}

void ServerCore::logAddFailure(std::map<std::string, std::uint64_t>& loggedGenerations, const std::string& clientId,
                               std::uint64_t generation, const char* what) {
    const auto loggedIt = loggedGenerations.find(clientId);
    if (loggedIt != loggedGenerations.end() && loggedIt->second == generation) return;
    loggedGenerations[clientId] = generation;
    options_.writeLog("client " + clientId + ": cannot add " + what + " (refused by the audio graph)");
}

void ServerCore::setSendTo(const RoutingSendTo& sendTo) {
    sendTosBySender_[sendTo.senderId] = sendTo;
    applyChanges();
}

void ServerCore::clearSendTo(const std::string& senderId) {
    if (sendTosBySender_.erase(senderId) == 1) applyChanges();
}

void ServerCore::retryPendingChanges() {
    if (hasPendingChanges_) {
        applyChanges();
    }
}

void ServerCore::updateListenerEndpoints() {
    for (const auto& [clientId, wantedClient] : wantedClients_) {
        const control::Session& session = wantedClient.session;
        if (!appliedListenerGenerations_.contains(clientId) || !isAppliedSourceCurrent(clientId, wantedClient.generation)) {
            continue;
        }
        const auto loggedIt = loggedRejectedGenerations_.find(clientId);
        const bool isRejectedLogged = loggedIt != loggedRejectedGenerations_.end() && loggedIt->second == wantedClient.generation;
        if (!isRejectedLogged) {
            if (const auto rejectedEndpoint = audioGraph_.getRejectedSourceEndpoint(clientId)) {
                loggedRejectedGenerations_[clientId] = wantedClient.generation;
                options_.writeLog("client " + clientId + ": RTP from " + RtpDemuxReceiver::formatEndpoint(*rejectedEndpoint) +
                                  " rejected, expected " + session.peerAddress);
            }
        }
        if (session.rtpPort) {
            continue;
        }
        const std::optional<UdpEndpoint> sourceEndpoint = audioGraph_.getSourceEndpoint(clientId);
        if (!sourceEndpoint) {
            continue;
        }
        const auto knownIt = listenerEndpoints_.find(clientId);
        if (knownIt != listenerEndpoints_.end() && RtpDemuxReceiver::isSameEndpoint(knownIt->second, *sourceEndpoint)) {
            continue;
        }
        const auto peerEndpoint = RtpDemuxReceiver::resolveEndpoint(session.peerAddress, 0);
        if (!peerEndpoint || !RtpDemuxReceiver::isSameAddress(*peerEndpoint, *sourceEndpoint)) {
            continue;
        }
        if (audioGraph_.setListenerEndpoint(clientId, *sourceEndpoint)) {
            listenerEndpoints_[clientId] = *sourceEndpoint;
            options_.writeLog("client " + clientId + " rtp from " + RtpDemuxReceiver::formatEndpoint(*sourceEndpoint));
        }
    }
}

bool ServerCore::isAppliedSourceCurrent(const std::string& clientId, std::uint64_t generation) const {
    const auto sourceIt = appliedSourceGenerations_.find(clientId);
    return sourceIt != appliedSourceGenerations_.end() && sourceIt->second == generation;
}

std::optional<UdpEndpoint> ServerCore::getListenerEndpoint(const std::string& clientId) const {
    const auto endpointIt = listenerEndpoints_.find(clientId);
    return endpointIt == listenerEndpoints_.end() ? std::nullopt : std::optional<UdpEndpoint>(endpointIt->second);
}

std::vector<std::string> ServerCore::getSessionClientIds() const {
    std::vector<std::string> clientIds;
    for (const auto& [clientId, wantedClient] : wantedClients_) {
        clientIds.push_back(clientId);
    }
    return clientIds;
}

JitterConfig ServerCore::getSessionJitter(const control::Session& session) const {
    return resolveClientConfig(settings_, session.clientId, getLinkText(session.link)).jitter;
}

std::uint32_t ServerCore::makeUniqueServerSsrc() {
    const auto isTaken = [this](std::uint32_t ssrc) {
        for (const auto& [clientId, wantedClient] : wantedClients_) {
            if (wantedClient.session.ssrc == ssrc) return true;
        }
        for (const auto& [clientId, listenerSsrc] : listenerServerSsrcs_) {
            if (listenerSsrc == ssrc) return true;
        }
        return false;
    };
    std::uint32_t serverSsrc = 0;
    while (serverSsrc == 0 || isTaken(serverSsrc)) {
        serverSsrc = options_.makeRandomNumber();
    }
    return serverSsrc;
}

void ServerCore::applyChanges() {
    bool isComplete = true;
    const auto isOutdated = [this](const std::string& clientId, std::uint64_t generation) {
        const auto wantedIt = wantedClients_.find(clientId);
        return wantedIt == wantedClients_.end() || wantedIt->second.generation != generation;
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
            isComplete = false;
            ++sourceIt;
        }
    }
    // Changed jitter re-creates the source, changed DSP is updated in place.
    for (const auto& [clientId, wantedClient] : wantedClients_) {
        if (isAppliedSourceCurrent(clientId, wantedClient.generation)) {
            if (appliedJitterConfigs_.at(clientId) != getSessionJitter(wantedClient.session)) {
                if (audioGraph_.removeSource(clientId)) {
                    appliedSourceGenerations_.erase(clientId);
                } else {
                    isComplete = false;
                }
            } else if (const InputDspConfig wantedDsp = resolveClientDsp(settings_, clientId);
                       appliedInputDsps_.at(clientId) != wantedDsp) {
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
    for (const auto& [clientId, wantedClient] : wantedClients_) {
        const control::Session& session = wantedClient.session;
        const bool hasSource = isAppliedSourceCurrent(clientId, wantedClient.generation);
        const bool hasListener = appliedListenerGenerations_.contains(clientId);
        const auto failedIt = failedClientGenerations_.find(clientId);
        if ((hasSource && hasListener) ||
            (failedIt != failedClientGenerations_.end() && failedIt->second == wantedClient.generation)) {
            continue;
        }
        const auto peerEndpoint = RtpDemuxReceiver::resolveEndpoint(session.peerAddress, session.rtpPort.value_or(0));
        if (!peerEndpoint) {
            options_.writeLog("bad address " + session.peerAddress);
            failedClientGenerations_[clientId] = wantedClient.generation;
            continue;
        }
        if (!hasSource) {
            const JitterConfig jitterConfig = getSessionJitter(session);
            const InputDspConfig inputDsp = resolveClientDsp(settings_, clientId);
            if (audioGraph_.addSource(clientId, session.ssrc, jitterConfig, inputDsp, *peerEndpoint)) {
                appliedSourceGenerations_[clientId] = wantedClient.generation;
                appliedJitterConfigs_[clientId] = jitterConfig;
                appliedInputDsps_[clientId] = inputDsp;
            } else {
                logAddFailure(loggedSourceFailureGenerations_, clientId, wantedClient.generation, "source");
                isComplete = false;
            }
        }
        if (!hasListener) {
            // A learned port is set once the client's first packet comes in.
            const std::optional<UdpEndpoint> listenerEndpoint =
                session.rtpPort ? peerEndpoint : std::optional<UdpEndpoint>{};
            const std::uint32_t serverSsrc = makeUniqueServerSsrc();
            if (audioGraph_.addListener(clientId, listenerEndpoint, serverSsrc, settings_.dsp.output)) {
                appliedListenerGenerations_[clientId] = wantedClient.generation;
                appliedOutputDsps_[clientId] = settings_.dsp.output;
                listenerServerSsrcs_[clientId] = serverSsrc;
                if (listenerEndpoint) {
                    listenerEndpoints_[clientId] = *listenerEndpoint;
                }
            } else {
                logAddFailure(loggedListenerFailureGenerations_, clientId, wantedClient.generation, "listener");
                isComplete = false;
            }
        }
    }
    std::vector<RoutingSendTo> sendTos;
    for (const auto& [senderId, sendTo] : sendTosBySender_) sendTos.push_back(sendTo);
    const bool isRoutingApplied = audioGraph_.applyRouting(buildRouting(settings_, stateDb_, getSessionClientIds(), std::move(sendTos)));
    hasPendingChanges_ = !isComplete || !isRoutingApplied;
}
