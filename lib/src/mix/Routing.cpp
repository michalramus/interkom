#include "mix/Routing.hpp"

#include <algorithm>

std::uint8_t getWeightFromVolume(int volumePercent) {
    int clampedPercent = std::clamp(volumePercent, 0, 200);
    int weight = (clampedPercent * 128 + 50) / 100;
    return static_cast<std::uint8_t>(std::min(weight, 255));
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
