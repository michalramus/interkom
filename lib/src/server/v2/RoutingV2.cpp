#include "server/v2/RoutingV2.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace v2 {

namespace {

// The listener's key of a target, or null.
const ClientKey* findKey(const RoutingClientV2& client, const std::string& target) {
    auto keyIt = std::ranges::find_if(client.keys, [&](const ClientKey& key) { return key.target == target; });
    return keyIt == client.keys.end() ? nullptr : &*keyIt;
}

bool isTalkingTo(const RoutingClientV2& talker, const std::string& target) {
    const ClientKey* key = findKey(talker, target);
    return key != nullptr && key->talk;
}

// How one talker reaches one listener.
struct TalkPath {
    int volume = 0;
    bool isDirect = false;
    std::string firstGroup; // kept with a direct path for when the direct talker is offline
};

// The loudest way the talker reaches the listener, or nothing if it does not.
std::optional<TalkPath> findTalkPath(const RoutingClientV2& listener, const RoutingClientV2& talker) {
    std::optional<TalkPath> talkPath;
    for (const ClientKey& key : listener.keys) {
        if (key.kind != TargetKind::Group || !key.hear || !isTalkingTo(talker, key.target)) continue;
        if (!talkPath) talkPath = TalkPath{key.volume, false, key.target};
        talkPath->volume = std::max(talkPath->volume, key.volume);
    }
    const ClientKey* talkerKey = findKey(listener, talker.name);
    bool isDirectHeard = isTalkingTo(talker, listener.name) && (talkerKey == nullptr || talkerKey->hear);
    if (isDirectHeard) {
        int directVolume = talkerKey != nullptr ? talkerKey->volume : 100;
        if (!talkPath) talkPath = TalkPath{directVolume, true, ""};
        talkPath->volume = std::max(talkPath->volume, directVolume);
        talkPath->isDirect = true;
    }
    return talkPath;
}

std::uint8_t getDimmedWeight(std::uint8_t weight, double dimDb) {
    double dimmedWeight = std::round(weight * std::pow(10.0, dimDb / 20.0));
    return static_cast<std::uint8_t>(std::clamp(dimmedWeight, 0.0, 255.0));
}

} // namespace

RoutingV2::RoutingV2(const std::vector<RoutingClientV2>& clients, double dimDb) {
    for (const RoutingClientV2& listener : clients) {
        ListenerResult& result = resultsByName_[listener.name];
        result.clientId = listener.clientId;
        std::vector<std::pair<const RoutingClientV2*, TalkPath>> heardTalkers;
        for (const RoutingClientV2& talker : clients) {
            if (talker.name == listener.name) continue;
            if (std::optional<TalkPath> talkPath = findTalkPath(listener, talker)) heardTalkers.emplace_back(&talker, *talkPath);
        }
        result.isDimmed = std::ranges::any_of(heardTalkers, [](const auto& heardTalker) {
            return heardTalker.second.isDirect && heardTalker.first->isOnline;
        });
        for (const auto& [talker, talkPath] : heardTalkers) {
            std::uint8_t weight = getWeightFromVolume(talkPath.volume);
            if (result.isDimmed && !talkPath.isDirect) weight = getDimmedWeight(weight, dimDb);
            result.mix.push_back({talker->clientId, weight});
            if (talkPath.isDirect && talker->isOnline) {
                result.talkers.push_back({talker->name, true, ""});
            } else if (!talkPath.firstGroup.empty()) {
                result.talkers.push_back({talker->name, false, talkPath.firstGroup});
            }
        }
        std::ranges::sort(result.mix, [](const MixSource& left, const MixSource& right) { return left.clientId < right.clientId; });
        std::ranges::sort(result.talkers, [](const TalkerRecord& left, const TalkerRecord& right) {
            if (left.isDirect != right.isDirect) return left.isDirect;
            return left.name < right.name;
        });
    }
}

std::vector<MixSource> RoutingV2::getMix(const std::string& listenerName) const {
    auto resultIt = resultsByName_.find(listenerName);
    return resultIt == resultsByName_.end() ? std::vector<MixSource>{} : resultIt->second.mix;
}

std::vector<TalkerRecord> RoutingV2::getTalkers(const std::string& listenerName) const {
    auto resultIt = resultsByName_.find(listenerName);
    return resultIt == resultsByName_.end() ? std::vector<TalkerRecord>{} : resultIt->second.talkers;
}

bool RoutingV2::isDimmed(const std::string& listenerName) const {
    auto resultIt = resultsByName_.find(listenerName);
    return resultIt != resultsByName_.end() && resultIt->second.isDimmed;
}

Routing RoutingV2::getRouting() const {
    std::map<std::string, std::vector<MixSource>> mixesByListenerId;
    for (const auto& [listenerName, result] : resultsByName_) mixesByListenerId[result.clientId] = result.mix;
    return Routing(mixesByListenerId);
}

} // namespace v2
