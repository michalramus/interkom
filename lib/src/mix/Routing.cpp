#include "mix/Routing.hpp"

#include <algorithm>

std::uint8_t getWeightFromVolume(int volumePercent) {
    int clampedPercent = std::clamp(volumePercent, 0, 200);
    int weight = (clampedPercent * 128 + 50) / 100;
    return static_cast<std::uint8_t>(std::min(weight, 255));
}

namespace {

GroupState getStateIn(const RoutingClient& client, const std::string& groupId) {
    auto stateIt = client.groupStates.find(groupId);
    return stateIt == client.groupStates.end() ? GroupState{} : stateIt->second;
}

bool isMemberOf(const RoutingClient& client, const std::string& groupId) {
    return std::ranges::find(client.groupIds, groupId) != client.groupIds.end();
}

// Keeps the louder weight when a source reaches the listener more than once.
void addSource(std::map<std::string, std::uint8_t>& weightsBySource, const std::string& sourceId,
               std::uint8_t weight) {
    std::uint8_t& sourceWeight = weightsBySource[sourceId];
    sourceWeight = std::max(sourceWeight, weight);
}

bool isKnown(const std::vector<RoutingClient>& clients, const std::string& clientId) {
    return std::ranges::any_of(clients, [&](const RoutingClient& client) { return client.clientId == clientId; });
}

bool isSendingExclusively(const std::vector<RoutingSendTo>& sendTos, const std::string& clientId) {
    return std::ranges::any_of(sendTos, [&](const RoutingSendTo& sendTo) {
        return sendTo.senderId == clientId && sendTo.isExclusive;
    });
}

// Weight at which the listener hears a SEND-TO; 0 when it is not a target.
std::uint8_t getSendToWeight(const RoutingSendTo& sendTo, const RoutingClient& listener) {
    if (sendTo.targetClientId) {
        return *sendTo.targetClientId == listener.clientId ? getWeightFromVolume(100) : 0;
    }
    bool isGroupTarget = sendTo.targetGroupId && isMemberOf(listener, *sendTo.targetGroupId);
    if (isGroupTarget && !getStateIn(listener, *sendTo.targetGroupId).deaf) {
        return getWeightFromVolume(getStateIn(listener, *sendTo.targetGroupId).volume);
    }
    return 0;
}

} // namespace

Routing::Routing(std::vector<RoutingClient> clients, std::vector<RoutingSendTo> sendTos) {
    for (const RoutingClient& listener : clients) {
        std::map<std::string, std::uint8_t> weightsBySource;
        for (const std::string& groupId : listener.groupIds) {
            GroupState listenerState = getStateIn(listener, groupId);
            if (listenerState.deaf) {
                continue;
            }
            for (const RoutingClient& source : clients) {
                bool isHeardInGroup = source.clientId != listener.clientId && isMemberOf(source, groupId) &&
                                      !getStateIn(source, groupId).mute &&
                                      !isSendingExclusively(sendTos, source.clientId);
                if (isHeardInGroup) {
                    addSource(weightsBySource, source.clientId, getWeightFromVolume(listenerState.volume));
                }
            }
        }
        for (const RoutingSendTo& sendTo : sendTos) {
            if (sendTo.senderId != listener.clientId && isKnown(clients, sendTo.senderId)) {
                addSource(weightsBySource, sendTo.senderId, getSendToWeight(sendTo, listener));
            }
        }
        std::vector<MixSource>& listenerMix = mixesByListener_[listener.clientId];
        for (const auto& [sourceId, weight] : weightsBySource) {
            if (weight > 0) {
                listenerMix.push_back({sourceId, weight});
            }
        }
    }
}

Routing::Routing(const std::map<std::string, std::vector<MixSource>>& mixesByListener) {
    for (const auto& [listenerId, listenerSources] : mixesByListener) {
        std::vector<MixSource>& listenerMix = mixesByListener_[listenerId];
        for (const MixSource& source : listenerSources) {
            if (source.weight > 0) listenerMix.push_back(source);
        }
    }
}

std::vector<MixSource> Routing::getMix(const std::string& listenerId) const {
    auto mixIt = mixesByListener_.find(listenerId);
    return mixIt == mixesByListener_.end() ? std::vector<MixSource>{} : mixIt->second;
}

bool Routing::isSilent(const std::string& listenerId) const { return getMix(listenerId).empty(); }

bool Routing::needsRtpFrom(const std::string& clientId) const {
    return std::ranges::any_of(mixesByListener_, [&](const auto& listenerAndMix) {
        return std::ranges::any_of(listenerAndMix.second,
                                   [&](const MixSource& source) { return source.clientId == clientId; });
    });
}
