#include "state/StateDb.hpp"

#include "config/ConfigCommon.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <utility>

namespace {

using hcl::Block;
using hcl::BlockPath;

constexpr int kMaxVolumePercent = 200;

std::string formatLabeled(const std::string& type, const std::string& label) { return type + " \"" + label + "\""; }

std::optional<std::string> checkOneLabel(const std::string& sourceName, const Block& block) {
    if (block.labels.size() == 1) {
        return std::nullopt;
    }
    return formatConfigError(sourceName, block.line, "block '" + block.type + "' needs exactly one label");
}

std::optional<std::string> readGroupBlock(const std::string& sourceName, const std::string& clientContext, const Block& block,
                                          std::map<std::string, GroupState>& groups) {
    if (auto error = checkOneLabel(sourceName, block)) return error;
    const std::string& groupId = block.labels[0];
    if (groups.count(groupId) > 0) {
        return formatConfigError(sourceName, block.line, "duplicate " + formatLabeled("group", groupId));
    }
    GroupState state;
    ConfigReader reader(sourceName, block.body, clientContext + " " + formatLabeled("group", groupId));
    reader.readBool("mute", state.mute);
    reader.readBool("deaf", state.deaf);
    std::uint32_t volume = static_cast<std::uint32_t>(state.volume);
    reader.readUint("volume", volume);
    if (volume > kMaxVolumePercent) {
        reader.setError(block.body.findAttribute("volume")->line, "attribute 'volume' must be 0 to 200");
    }
    if (auto error = reader.finish({})) return error;
    state.volume = static_cast<int>(volume);
    groups[groupId] = state;
    return std::nullopt;
}

// Days since 1970-01-01 to a civil date.
void getCivilDate(long long daysSinceEpoch, long long& year, unsigned& month, unsigned& day) {
    const long long shifted = daysSinceEpoch + 719468;
    const long long era = (shifted >= 0 ? shifted : shifted - 146096) / 146097;
    const unsigned dayOfEra = static_cast<unsigned>(shifted - era * 146097);
    const unsigned yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
    const unsigned dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const unsigned monthIndex = (5 * dayOfYear + 2) / 153;
    day = dayOfYear - (153 * monthIndex + 2) / 5 + 1;
    month = monthIndex < 10 ? monthIndex + 3 : monthIndex - 9;
    year = static_cast<long long>(yearOfEra) + era * 400 + (month <= 2 ? 1 : 0);
}

std::optional<std::string> toError(const std::optional<hcl::HclError>& error) {
    if (!error) {
        return std::nullopt;
    }
    return error->message;
}

std::optional<std::string> setFlagAttribute(hcl::HclDocument& document, const BlockPath& path, const char* name, bool value) {
    return toError(document.setAttribute(path, name, hcl::Value(value)));
}

// Writes a group entry; only attributes that differ from the old state, or all for a new entry.
std::optional<std::string> writeGroup(hcl::HclDocument& document, const BlockPath& groupPath, const GroupState& nextState,
                                      const GroupState* previousState) {
    if (previousState == nullptr || previousState->mute != nextState.mute) {
        if (auto error = setFlagAttribute(document, groupPath, "mute", nextState.mute)) return error;
    }
    if (previousState == nullptr || previousState->deaf != nextState.deaf) {
        if (auto error = setFlagAttribute(document, groupPath, "deaf", nextState.deaf)) return error;
    }
    if (previousState == nullptr || previousState->volume != nextState.volume) {
        if (auto error = toError(document.setAttribute(groupPath, "volume", hcl::Value(nextState.volume)))) return error;
    }
    return std::nullopt;
}

std::optional<std::string> writeStringAttribute(hcl::HclDocument& document, const BlockPath& path, const char* name,
                                                const std::string& value, const std::string* previousValue) {
    if (previousValue != nullptr && *previousValue == value) {
        return std::nullopt;
    }
    return toError(document.setAttribute(path, name, hcl::Value(value)));
}

std::optional<std::string> writeUnknown(hcl::HclDocument& document, const BlockPath& path, const UnknownClientState& nextState,
                                        const UnknownClientState* previousState) {
    if (auto error = writeStringAttribute(document, path, "firstSeen", nextState.firstSeen,
                                          previousState ? &previousState->firstSeen : nullptr)) return error;
    if (auto error = writeStringAttribute(document, path, "lastSeen", nextState.lastSeen,
                                          previousState ? &previousState->lastSeen : nullptr)) return error;
    if (auto error = writeStringAttribute(document, path, "link", nextState.link,
                                          previousState ? &previousState->link : nullptr)) return error;
    return writeStringAttribute(document, path, "type", nextState.type, previousState ? &previousState->type : nullptr);
}

std::string getLabel(const std::map<std::string, std::string>& labels, const std::string& id) {
    const auto found = labels.find(id);
    return found == labels.end() ? id : found->second;
}

} // namespace

std::string formatIsoUtc(StateTime time) {
    const long long totalSeconds = std::chrono::duration_cast<std::chrono::seconds>(time.time_since_epoch()).count();
    long long days = totalSeconds / 86400;
    long long secondOfDay = totalSeconds % 86400;
    if (secondOfDay < 0) {
        secondOfDay += 86400;
        --days;
    }
    long long year = 0;
    unsigned month = 0;
    unsigned day = 0;
    getCivilDate(days, year, month, day);
    char text[32];
    std::snprintf(text, sizeof(text), "%04lld-%02u-%02uT%02lld:%02lld:%02lldZ", year, month, day, secondOfDay / 3600,
                  secondOfDay % 3600 / 60, secondOfDay % 60);
    return text;
}

StateLoadResult StateDb::parse(std::string text, std::string sourceName) {
    hcl::ParseResult parsed = hcl::HclDocument::parse(std::move(text), sourceName);
    if (!parsed.isOk()) {
        return {std::nullopt, parsed.error->message};
    }
    StateDb db(std::move(*parsed.document), sourceName);
    ConfigReader rootReader(sourceName, db.document_.getRoot(), "");
    for (const hcl::BodyItem& item : db.document_.getRoot().items) {
        if (!item.isBlock()) {
            continue;
        }
        const Block& block = item.getBlock();
        if (block.type == "client") {
            if (auto error = checkOneLabel(sourceName, block)) return {std::nullopt, error};
            const std::string clientId = toLowerAscii(block.labels[0]);
            if (db.clientLabels_.count(clientId) > 0) {
                return {std::nullopt, formatConfigError(sourceName, block.line, "duplicate " + formatLabeled("client", clientId))};
            }
            const std::string context = formatLabeled("client", clientId);
            ConfigReader clientReader(sourceName, block.body, context);
            ClientGroups groups;
            for (const hcl::Block* groupBlock : block.body.getBlocks()) {
                if (groupBlock->type != "group") {
                    continue;
                }
                if (auto error = readGroupBlock(sourceName, context, *groupBlock, groups)) return {std::nullopt, error};
            }
            if (auto error = clientReader.finish({"group"})) return {std::nullopt, error};
            db.clientLabels_[clientId] = block.labels[0];
            db.clients_[clientId] = std::move(groups);
        } else if (block.type == "unknown") {
            if (auto error = checkOneLabel(sourceName, block)) return {std::nullopt, error};
            const std::string clientId = toLowerAscii(block.labels[0]);
            if (db.unknownLabels_.count(clientId) > 0) {
                return {std::nullopt, formatConfigError(sourceName, block.line, "duplicate " + formatLabeled("unknown", clientId))};
            }
            UnknownClientState state;
            ConfigReader unknownReader(sourceName, block.body, formatLabeled("unknown", clientId));
            unknownReader.readString("firstSeen", state.firstSeen);
            unknownReader.readString("lastSeen", state.lastSeen);
            unknownReader.readString("link", state.link);
            unknownReader.readString("type", state.type);
            if (auto error = unknownReader.finish({})) return {std::nullopt, error};
            db.unknownLabels_[clientId] = block.labels[0];
            db.unknownClients_[clientId] = std::move(state);
        }
    }
    if (auto error = rootReader.finish({"client", "unknown"})) {
        return {std::nullopt, error};
    }
    return {std::move(db), std::nullopt};
}

StateLoadResult StateDb::loadFile(const std::string& path) {
    std::error_code statusError;
    const std::filesystem::file_status fileStatus = std::filesystem::status(hcl::getPathFromUtf8(path), statusError);
    const bool isMissing = fileStatus.type() == std::filesystem::file_type::not_found ||
                           statusError == std::errc::no_such_file_or_directory || statusError == std::errc::not_a_directory;
    if (isMissing) {
        return parse("", path);
    }
    if (statusError) {
        return {std::nullopt, path + ": " + statusError.message()};
    }
    hcl::ParseResult loaded = hcl::HclDocument::loadFile(path);
    if (!loaded.isOk()) {
        return {std::nullopt, loaded.error->message};
    }
    return parse(loaded.document->toString(), path);
}

GroupState StateDb::getGroupState(const std::string& clientId, const std::string& groupId) const {
    const auto clientEntry = clients_.find(toLowerAscii(clientId));
    if (clientEntry == clients_.end()) {
        return {};
    }
    const auto groupEntry = clientEntry->second.find(groupId);
    return groupEntry == clientEntry->second.end() ? GroupState{} : groupEntry->second;
}

std::map<std::string, GroupState> StateDb::getClientStates(const std::string& clientId) const {
    const auto clientEntry = clients_.find(toLowerAscii(clientId));
    return clientEntry == clients_.end() ? ClientGroups{} : clientEntry->second;
}

std::vector<std::string> StateDb::getClientIds() const {
    std::vector<std::string> clientIds;
    for (const auto& entry : clients_) {
        if (entry.second.empty()) {
            continue;
        }
        clientIds.push_back(entry.first);
    }
    return clientIds;
}

std::optional<std::string> StateDb::commit(Snapshot nextSnapshot) {
    hasAppliedLastWrite_ = false;
    hcl::HclDocument nextDocument = document_;
    std::map<std::string, std::string> nextClientLabels = clientLabels_;
    std::map<std::string, std::string> nextUnknownLabels = unknownLabels_;
    bool isChanged = false;

    for (const auto& [clientId, groups] : clients_) {
        const BlockPath clientPath{{"client", {getLabel(clientLabels_, clientId)}}};
        if (nextSnapshot.clients.count(clientId) == 0) {
            if (auto error = toError(nextDocument.removeBlock(clientPath))) return error;
            nextClientLabels.erase(clientId);
            isChanged = true;
            continue;
        }
        const ClientGroups& nextGroups = nextSnapshot.clients.at(clientId);
        for (const auto& [groupId, state] : groups) {
            if (nextGroups.count(groupId) == 0) {
                BlockPath groupPath = clientPath;
                groupPath.push_back({"group", {groupId}});
                if (auto error = toError(nextDocument.removeBlock(groupPath))) return error;
                isChanged = true;
            }
        }
    }
    for (const auto& [clientId, nextGroups] : nextSnapshot.clients) {
        const auto previousClient = clients_.find(clientId);
        if (previousClient == clients_.end()) {
            nextClientLabels[clientId] = clientId;
            if (auto error = toError(nextDocument.addBlock({}, "client", {clientId}))) return error;
            isChanged = true;
        }
        const BlockPath clientPath{{"client", {getLabel(nextClientLabels, clientId)}}};
        for (const auto& [groupId, nextState] : nextGroups) {
            const GroupState* previousState = nullptr;
            if (previousClient != clients_.end()) {
                const auto previousGroup = previousClient->second.find(groupId);
                if (previousGroup != previousClient->second.end()) {
                    previousState = &previousGroup->second;
                }
            }
            if (previousState != nullptr && *previousState == nextState) {
                continue;
            }
            BlockPath groupPath = clientPath;
            groupPath.push_back({"group", {groupId}});
            if (previousState == nullptr) {
                if (auto error = toError(nextDocument.addBlock(clientPath, "group", {groupId}))) return error;
            }
            if (auto error = writeGroup(nextDocument, groupPath, nextState, previousState)) return error;
            isChanged = true;
        }
    }
    for (const auto& [clientId, state] : unknownClients_) {
        if (nextSnapshot.unknownClients.count(clientId) == 0) {
            if (auto error = toError(nextDocument.removeBlock({{"unknown", {getLabel(unknownLabels_, clientId)}}}))) return error;
            nextUnknownLabels.erase(clientId);
            isChanged = true;
        }
    }
    for (const auto& [clientId, nextState] : nextSnapshot.unknownClients) {
        const auto previousEntry = unknownClients_.find(clientId);
        const bool isNew = previousEntry == unknownClients_.end();
        if (!isNew && previousEntry->second == nextState) {
            continue;
        }
        if (isNew) {
            nextUnknownLabels[clientId] = clientId;
            if (auto error = toError(nextDocument.addBlock({}, "unknown", {clientId}))) return error;
        }
        const BlockPath unknownPath{{"unknown", {getLabel(nextUnknownLabels, clientId)}}};
        if (auto error = writeUnknown(nextDocument, unknownPath, nextState, isNew ? nullptr : &previousEntry->second)) return error;
        isChanged = true;
    }

    if (!isChanged) {
        return std::nullopt;
    }
    const std::optional<hcl::HclError> saveError = saveFunction_(nextDocument, path_);
    if (saveError && !saveError->isFileReplaced) {
        return saveError->message;
    }
    document_ = std::move(nextDocument);
    clients_ = std::move(nextSnapshot.clients);
    unknownClients_ = std::move(nextSnapshot.unknownClients);
    clientLabels_ = std::move(nextClientLabels);
    unknownLabels_ = std::move(nextUnknownLabels);
    hasAppliedLastWrite_ = true;
    return toError(saveError);
}

std::optional<std::string> StateDb::setGroupFlags(const std::string& clientId, const std::optional<std::string>& groupId,
                                                  const std::vector<std::string>& memberGroupIds, bool GroupState::*flag,
                                                  bool value) {
    hasAppliedLastWrite_ = false;
    if (groupId && std::find(memberGroupIds.begin(), memberGroupIds.end(), *groupId) == memberGroupIds.end()) {
        return "client is not a member of group '" + *groupId + "'";
    }
    const std::vector<std::string> groupIds = groupId ? std::vector<std::string>{*groupId} : memberGroupIds;
    if (groupIds.empty()) {
        return std::nullopt;
    }
    Snapshot nextSnapshot = getSnapshot();
    const std::string canonicalId = toLowerAscii(clientId);
    for (const std::string& changedGroupId : groupIds) {
        nextSnapshot.clients[canonicalId][changedGroupId].*flag = value;
    }
    return commit(std::move(nextSnapshot));
}

std::optional<std::string> StateDb::setMute(const std::string& clientId, const std::optional<std::string>& groupId,
                                            bool isMuted, const std::vector<std::string>& memberGroupIds) {
    return setGroupFlags(clientId, groupId, memberGroupIds, &GroupState::mute, isMuted);
}

std::optional<std::string> StateDb::setDeaf(const std::string& clientId, const std::optional<std::string>& groupId,
                                            bool isDeaf, const std::vector<std::string>& memberGroupIds) {
    return setGroupFlags(clientId, groupId, memberGroupIds, &GroupState::deaf, isDeaf);
}

std::optional<std::string> StateDb::setVolume(const std::string& clientId, const std::string& groupId, int volumePercent) {
    hasAppliedLastWrite_ = false;
    if (volumePercent < 0 || volumePercent > kMaxVolumePercent) {
        return "volume must be 0 to 200";
    }
    Snapshot nextSnapshot = getSnapshot();
    nextSnapshot.clients[toLowerAscii(clientId)][groupId].volume = volumePercent;
    return commit(std::move(nextSnapshot));
}

std::optional<std::string> StateDb::recordUnknownClient(const std::string& clientId, const std::string& link,
                                                        const std::string& type, StateTime now) {
    hasAppliedLastWrite_ = false;
    Snapshot nextSnapshot = getSnapshot();
    UnknownClientState& state = nextSnapshot.unknownClients[toLowerAscii(clientId)];
    const std::string nowText = formatIsoUtc(now);
    if (state.firstSeen.empty()) {
        state.firstSeen = nowText;
    }
    state.lastSeen = nowText;
    state.link = link;
    state.type = type;
    return commit(std::move(nextSnapshot));
}

std::optional<std::string> StateDb::removeUnknownClient(const std::string& clientId) {
    hasAppliedLastWrite_ = false;
    Snapshot nextSnapshot = getSnapshot();
    nextSnapshot.unknownClients.erase(toLowerAscii(clientId));
    return commit(std::move(nextSnapshot));
}

std::optional<std::string> StateDb::cleanUp(const ServerSettings& settings) {
    hasAppliedLastWrite_ = false;
    Snapshot nextSnapshot = getSnapshot();
    for (auto clientEntry = nextSnapshot.clients.begin(); clientEntry != nextSnapshot.clients.end();) {
        if (settings.findClient(clientEntry->first) == nullptr) {
            clientEntry = nextSnapshot.clients.erase(clientEntry);
            continue;
        }
        for (auto groupEntry = clientEntry->second.begin(); groupEntry != clientEntry->second.end();) {
            const auto groupConfig = std::find_if(settings.groups.begin(), settings.groups.end(),
                                                  [&](const GroupEntry& group) { return group.id == groupEntry->first; });
            const bool isMember = groupConfig != settings.groups.end() &&
                                  std::find(groupConfig->members.begin(), groupConfig->members.end(), clientEntry->first) !=
                                      groupConfig->members.end();
            groupEntry = isMember ? std::next(groupEntry) : clientEntry->second.erase(groupEntry);
        }
        clientEntry = clientEntry->second.empty() ? nextSnapshot.clients.erase(clientEntry) : std::next(clientEntry);
    }
    for (auto unknownEntry = nextSnapshot.unknownClients.begin(); unknownEntry != nextSnapshot.unknownClients.end();) {
        unknownEntry = settings.findClient(unknownEntry->first) != nullptr ? nextSnapshot.unknownClients.erase(unknownEntry)
                                                                           : std::next(unknownEntry);
    }
    return commit(std::move(nextSnapshot));
}

std::string describeStateDb(const StateDb& db) {
    std::ostringstream text;
    const std::vector<std::string> clientIds = db.getClientIds();
    text << "state: " << clientIds.size() << " clients, " << db.getUnknownClients().size() << " unknown\n";
    for (const std::string& clientId : clientIds) {
        text << "  client " << clientId << "\n";
        for (const auto& [groupId, state] : db.getClientStates(clientId)) {
            text << "    group " << groupId << ": mute " << (state.mute ? "yes" : "no") << ", deaf " << (state.deaf ? "yes" : "no")
                 << ", volume " << state.volume << "\n";
        }
    }
    for (const auto& [clientId, state] : db.getUnknownClients()) {
        text << "  unknown " << clientId << ": link " << state.link << ", type " << state.type << ", last seen "
             << state.lastSeen << "\n";
    }
    return text.str();
}
