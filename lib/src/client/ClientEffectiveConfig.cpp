#include "client/ClientEffectiveConfig.hpp"

#include "Config.hpp"
#include "config/ConfigReader.hpp"

#include <charconv>

namespace {

// The items of a list value; an empty value is an empty list.
std::vector<std::string> splitList(std::string_view listText) {
    std::vector<std::string> listItems;
    if (listText.empty()) return listItems;
    std::size_t itemStart = 0;
    while (true) {
        const std::size_t commaIndex = listText.find(',', itemStart);
        listItems.emplace_back(listText.substr(itemStart, commaIndex - itemStart));
        if (commaIndex == std::string_view::npos) break;
        itemStart = commaIndex + 1;
    }
    return listItems;
}

void readUintArg(const protocol::Frame& frame, std::string_view key, std::uint32_t& target) {
    if (const std::string* valueText = frame.getArg(key)) {
        if (const auto parsedValue = parseUint(*valueText)) target = *parsedValue;
    }
}

void readFlagArg(const protocol::Frame& frame, std::string_view key, bool& target) {
    if (const std::string* valueText = frame.getArg(key)) {
        if (const auto parsedFlag = parseFlag(*valueText)) target = *parsedFlag;
    }
}

// Sets one `jitter.<field>` value; invalid values are skipped.
void readJitterArg(JitterConfig& jitter, std::string_view fieldName, std::string_view valueText) {
    if (fieldName == "depthLevelsChunks") {
        hcl::List levelValues;
        for (const std::string& levelText : splitList(valueText)) {
            const auto level = parseUint(levelText);
            if (!level) return;
            levelValues.emplace_back(std::int64_t{*level});
        }
        assignJitterField(jitter, fieldName, hcl::Value(std::move(levelValues)));
        return;
    }
    if (const auto fieldValue = parseUint(valueText)) {
        assignJitterField(jitter, fieldName, hcl::Value(std::int64_t{*fieldValue}));
    }
}

} // namespace

std::optional<std::uint32_t> parseUint(std::string_view text) {
    if (text.empty() || (text.size() > 1 && text.front() == '0')) return std::nullopt;
    std::uint32_t parsedValue = 0;
    const auto [endPointer, errorCode] = std::from_chars(text.data(), text.data() + text.size(), parsedValue);
    if (errorCode != std::errc{} || endPointer != text.data() + text.size()) return std::nullopt;
    return parsedValue;
}

std::optional<bool> parseFlag(std::string_view text) {
    if (text == "0") return false;
    if (text == "1") return true;
    return std::nullopt;
}

ClientEffectiveConfig parseClientConfig(const protocol::Frame& frame) {
    ClientEffectiveConfig config;
    readFlagArg(frame, "known", config.isKnown);
    if (const std::string* nameText = frame.getArg("name")) config.name = *nameText;
    readUintArg(frame, "audio.sampleRate", config.audio.sampleRate);
    readUintArg(frame, "audio.framesPerChunk", config.audio.framesPerChunk);
    readUintArg(frame, "ping.intervalMs", config.pingIntervalMs);
    constexpr std::string_view kJitterPrefix = "jitter.";
    for (const auto& [key, valueText] : frame.args) {
        if (key.starts_with(kJitterPrefix)) {
            readJitterArg(config.jitter, std::string_view(key).substr(kJitterPrefix.size()), valueText);
        }
    }
    if (const std::string* groupsText = frame.getArg("groups")) {
        for (std::string& groupId : splitList(*groupsText)) {
            ClientGroupState group{.id = groupId};
            const std::string prefix = "groups." + groupId + ".";
            if (const std::string* groupName = frame.getArg(prefix + "name")) group.name = *groupName;
            readFlagArg(frame, prefix + "mute", group.isMuted);
            readFlagArg(frame, prefix + "deaf", group.isDeaf);
            readUintArg(frame, prefix + "volume", group.volume);
            config.groups.push_back(std::move(group));
        }
    }
    if (const std::string* clientsText = frame.getArg("clients")) {
        for (std::string& peerId : splitList(*clientsText)) {
            ClientPeer peer{.id = peerId};
            if (const std::string* peerName = frame.getArg("clients." + peerId + ".name")) peer.name = *peerName;
            config.clients.push_back(std::move(peer));
        }
    }
    return config;
}

std::optional<std::string> validateClientConfig(const ClientEffectiveConfig& config) {
    if (const auto audioError = validate(config.audio)) return audioError;
    return validate(config.jitter);
}

std::vector<GroupFlag> parseGroupFlags(const protocol::Frame& frame, std::string_view flagName) {
    std::vector<GroupFlag> groupFlags;
    const std::string* groupsText = frame.getArg("groups");
    if (groupsText == nullptr) return groupFlags;
    for (std::string& groupId : splitList(*groupsText)) {
        const std::string* flagText = frame.getArg("groups." + groupId + "." + std::string(flagName));
        if (flagText == nullptr) continue;
        if (const auto flagValue = parseFlag(*flagText)) groupFlags.push_back({std::move(groupId), *flagValue});
    }
    return groupFlags;
}
