#include "server/ServerCommands.hpp"

#include <algorithm>
#include <utility>

#include "config/ConfigCommon.hpp"

namespace {

constexpr const char* kNoSessionMessage = "no session for this connection";

protocol::Frame makeErrorReply(const protocol::Frame& request, std::uint32_t responseCode, std::string message) {
    protocol::Frame response = protocol::makeResponse(request, responseCode);
    response.args.emplace_back("error", std::move(message));
    return response;
}

const char* getStateKey(control::StateKind kind) {
    return kind == control::StateKind::Mute ? "mute" : "deaf";
}

// A protocol uint up to maxValue: digits only, no leading zeros.
std::optional<std::uint32_t> parseBoundedNumber(const std::string& text, std::uint32_t maxValue) {
    if (text.empty() || text.size() > 10 || (text.size() > 1 && text[0] == '0')) return std::nullopt;
    if (!std::ranges::all_of(text, [](char character) { return character >= '0' && character <= '9'; })) return std::nullopt;
    const unsigned long long value = std::stoull(text);
    if (value > maxValue) return std::nullopt;
    return static_cast<std::uint32_t>(value);
}

// Lowercase canonical uuid.
bool isClientIdFormat(const std::string& text) {
    return isUuid(text) && toLowerAscii(text) == text;
}

// 1 to 32 of a-z 0-9 _ -.
bool isGroupIdFormat(const std::string& text) {
    return !text.empty() && text.size() <= 32 && std::ranges::all_of(text, [](char character) {
        return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '_' ||
               character == '-';
    });
}

constexpr std::uint32_t kMaxAlarmSeconds = 60;
constexpr int kMaxPercent = 200;

constexpr auto kRetryInterval = std::chrono::seconds(1);

// The MUTE/UNMUTE/DEAF/UNDEAF request for a state change.
protocol::Frame makeStateRequest(control::StateKind kind, bool value, const std::optional<std::string>& groupId) {
    protocol::Frame request;
    request.commandClass = 2;
    if (kind == control::StateKind::Mute) {
        request.command = value ? "MUTE" : "UNMUTE";
        request.commandId = value ? 5 : 6;
    } else {
        request.command = value ? "DEAF" : "UNDEAF";
        request.commandId = value ? 7 : 8;
    }
    if (groupId) request.args.emplace_back("group", *groupId);
    return request;
}

} // namespace

ServerCommands::ServerCommands(control::ControlLink& link, control::SessionRegistry& registry, const ServerSettings& settings,
                               StateDb& stateDb, ServerCore& core, ClockFunction clock, LogFunction writeLog)
    : link_(link), registry_(registry), settings_(settings), stateDb_(stateDb), core_(core), clock_(std::move(clock)),
      writeLog_(std::move(writeLog)) {
    if (!writeLog_) writeLog_ = [](const std::string&) {};
}

std::optional<protocol::Frame> ServerCommands::onRequest(control::ConnectionId connectionId, const protocol::Frame& request) {
    if (request.commandClass == 2) {
        switch (request.commandId) {
        case 5: return handleStateCommand(connectionId, request, control::StateKind::Mute, true);
        case 6: return handleStateCommand(connectionId, request, control::StateKind::Mute, false);
        case 7: return handleStateCommand(connectionId, request, control::StateKind::Deaf, true);
        case 8: return handleStateCommand(connectionId, request, control::StateKind::Deaf, false);
        default: break;
        }
    }
    if (request.commandClass == 4 && request.commandId == 1) return handleSendTo(connectionId, request);
    if (request.commandClass == 4 && request.commandId == 2) return handleSendStop(connectionId, request);
    if (request.commandClass == 4 && request.commandId == 3) return handleAlarm(connectionId, request);
    return std::nullopt;
}

std::uint32_t ServerCommands::requestClientState(const std::string& clientId, control::StateKind kind,
                                                 const std::optional<std::string>& groupId, bool value) {
    if (settings_.findClient(clientId) == nullptr) return protocol::code::kNotFound;
    const std::vector<std::string> memberGroupIds = getMemberGroupIds(clientId);
    if (groupId && std::ranges::find(memberGroupIds, *groupId) == memberGroupIds.end()) return protocol::code::kNotFound;

    const std::optional<std::string> saveError = kind == control::StateKind::Mute
                                                     ? stateDb_.setMute(clientId, groupId, value, memberGroupIds)
                                                     : stateDb_.setDeaf(clientId, groupId, value, memberGroupIds);
    core_.updateRouting();
    if (saveError) writeLog_("state: " + *saveError);
    if (saveError && !stateDb_.hasAppliedLastWrite()) return protocol::code::kInternalError;
    if (const control::Session* session = registry_.findSession(clientId)) placeStateSlot(*session, kind, groupId, value);
    return protocol::code::kOk;
}

bool ServerCommands::requestClientVolume(const std::string& clientId, int volumePercent) {
    return sendPercentRequest(clientId, "SET-VOLUME", 1, "volume", volumePercent);
}

bool ServerCommands::requestClientGain(const std::string& clientId, int gainPercent) {
    return sendPercentRequest(clientId, "SET-GAIN", 2, "gain", gainPercent);
}

bool ServerCommands::sendPercentRequest(const std::string& clientId, const char* command, std::uint32_t commandId,
                                        const char* key, int percent) {
    if (percent < 0 || percent > kMaxPercent) return false;
    const control::Session* session = registry_.findSession(clientId);
    if (session == nullptr || !session->connectionId) return false;
    protocol::Frame request;
    request.command = command;
    request.commandClass = 2;
    request.commandId = commandId;
    request.args.emplace_back(key, std::to_string(percent));
    link_.sendRequest(*session->connectionId, std::move(request),
                      [this, lifetime = std::weak_ptr<bool>(lifetimeToken_), clientId](std::optional<protocol::Frame> response) {
                          if (lifetime.expired() || !response || *response->responseCode == protocol::code::kOk) return;
                          writeLog_("client " + clientId + " refused " + response->command + ": " +
                                    std::to_string(*response->responseCode));
                      });
    return true;
}

void ServerCommands::onSettingsReloaded() {
    std::erase_if(stateSlots_, [this](const auto& slotEntry) {
        const auto& [clientId, kind, groupId] = slotEntry.first;
        const std::vector<std::string> memberGroupIds = getMemberGroupIds(clientId);
        if (settings_.findClient(clientId) == nullptr) return true;
        return groupId && std::ranges::find(memberGroupIds, *groupId) == memberGroupIds.end();
    });
}

void ServerCommands::onTick() {
    const control::SteadyTime now = clock_();
    for (auto slotIt = stateSlots_.begin(); slotIt != stateSlots_.end();) {
        const control::Session* session = registry_.findSession(std::get<0>(slotIt->first));
        if (session == nullptr || session->sessionNumber != slotIt->second.sessionNumber) {
            slotIt = stateSlots_.erase(slotIt);
            continue;
        }
        if (session->connectionId && now - slotIt->second.lastSentTime >= kRetryInterval) {
            sendStateAttempt(slotIt->first, slotIt->second, *session->connectionId);
        }
        ++slotIt;
    }
}

void ServerCommands::placeStateSlot(const control::Session& session, control::StateKind kind,
                                    const std::optional<std::string>& groupId, bool value) {
    if (groupId) {
        splitAllGroupsSlot(session.clientId, kind);
    } else {
        std::erase_if(stateSlots_, [&](const auto& keyAndSlot) {
            return std::get<0>(keyAndSlot.first) == session.clientId && std::get<1>(keyAndSlot.first) == kind;
        });
    }
    const StateSlotKey slotKey{session.clientId, kind, groupId};
    StateSlot& slot = stateSlots_[slotKey];
    slot = StateSlot{session.sessionNumber, value, nextSlotNumber_++, clock_()};
    if (session.connectionId) sendStateAttempt(slotKey, slot, *session.connectionId);
}

void ServerCommands::splitAllGroupsSlot(const std::string& clientId, control::StateKind kind) {
    const auto allGroupsIt = stateSlots_.find({clientId, kind, std::nullopt});
    if (allGroupsIt == stateSlots_.end()) return;
    const StateSlot allGroupsSlot = allGroupsIt->second;
    stateSlots_.erase(allGroupsIt);
    for (const std::string& groupId : getMemberGroupIds(clientId)) {
        StateSlot groupSlot = allGroupsSlot;
        groupSlot.slotNumber = nextSlotNumber_++;
        stateSlots_[{clientId, kind, groupId}] = groupSlot;
    }
}

void ServerCommands::dropStateSlots(const std::string& clientId, control::StateKind kind,
                                    const std::vector<std::string>& groupIds) {
    splitAllGroupsSlot(clientId, kind);
    for (const std::string& groupId : groupIds) stateSlots_.erase({clientId, kind, groupId});
}

void ServerCommands::sendStateAttempt(const StateSlotKey& slotKey, StateSlot& slot, control::ConnectionId connectionId) {
    slot.lastSentTime = clock_();
    const auto& [clientId, kind, groupId] = slotKey;
    link_.sendRequest(connectionId, makeStateRequest(kind, slot.value, groupId),
                      [this, lifetime = std::weak_ptr<bool>(lifetimeToken_), slotKey, slotNumber = slot.slotNumber](
                          std::optional<protocol::Frame> response) {
                          if (lifetime.expired() || !response) return;
                          const auto slotIt = stateSlots_.find(slotKey);
                          if (slotIt == stateSlots_.end() || slotIt->second.slotNumber != slotNumber) return;
                          if (*response->responseCode != protocol::code::kOk) {
                              writeLog_("client " + std::get<0>(slotKey) + " refused " + response->command + ": " +
                                        std::to_string(*response->responseCode));
                          }
                          stateSlots_.erase(slotIt);
                      });
}

protocol::Frame ServerCommands::handleStateCommand(control::ConnectionId connectionId, const protocol::Frame& request,
                                                   control::StateKind kind, bool value) {
    const control::Session* session = registry_.findSessionByConnection(connectionId);
    if (session == nullptr) return makeErrorReply(request, control::code::kNoSession, kNoSessionMessage);
    const std::string clientId = session->clientId;
    if (!session->isKnown) return makeStateResponse(request, protocol::code::kOk, clientId, kind);

    const std::vector<std::string> memberGroupIds = getMemberGroupIds(clientId);
    const std::string* groupArg = request.getArg("group");
    if (groupArg != nullptr && !isGroupIdFormat(*groupArg)) {
        return makeStateResponse(request, control::code::kInvalidArgument, clientId, kind, "group must be a gid");
    }
    if (groupArg != nullptr && std::ranges::find(memberGroupIds, *groupArg) == memberGroupIds.end()) {
        return makeStateResponse(request, protocol::code::kNotFound, clientId, kind,
                                 isConfigGroup(*groupArg) ? "not a member of the group" : "unknown group");
    }

    const std::vector<std::string> coveredGroupIds = groupArg != nullptr ? std::vector<std::string>{*groupArg} : memberGroupIds;
    std::vector<std::string> appliedGroupIds;
    for (const std::string& groupId : coveredGroupIds) {
        const std::optional<std::uint32_t> highestFrameId = registry_.getHighestFrameId(clientId, kind, groupId);
        if (!highestFrameId || request.frameId >= *highestFrameId) appliedGroupIds.push_back(groupId);
    }
    if (appliedGroupIds.empty()) return makeStateResponse(request, protocol::code::kOk, clientId, kind);

    const std::optional<std::string> saveError = kind == control::StateKind::Mute
                                                     ? stateDb_.setMute(clientId, std::nullopt, value, appliedGroupIds)
                                                     : stateDb_.setDeaf(clientId, std::nullopt, value, appliedGroupIds);
    core_.updateRouting();
    if (saveError) writeLog_("state: " + *saveError);
    if (saveError && !stateDb_.hasAppliedLastWrite()) {
        return makeStateResponse(request, protocol::code::kInternalError, clientId, kind, "state not saved");
    }
    for (const std::string& groupId : appliedGroupIds) registry_.setHighestFrameId(clientId, kind, groupId, request.frameId);
    dropStateSlots(clientId, kind, appliedGroupIds);
    return makeStateResponse(request, protocol::code::kOk, clientId, kind);
}

protocol::Frame ServerCommands::handleSendTo(control::ConnectionId connectionId, const protocol::Frame& request) {
    const control::Session* session = registry_.findSessionByConnection(connectionId);
    if (session == nullptr) return makeErrorReply(request, control::code::kNoSession, kNoSessionMessage);
    if (!session->isKnown) return makeErrorReply(request, protocol::code::kForbidden, "unknown client");

    const std::string* clientArg = request.getArg("client");
    const std::string* groupArg = request.getArg("group");
    const std::string* exclusiveArg = request.getArg("exclusive");
    if (clientArg != nullptr && groupArg != nullptr) {
        return makeErrorReply(request, control::code::kInvalidArgument, "client and group both given");
    }
    if (clientArg == nullptr && groupArg == nullptr) {
        return makeErrorReply(request, control::code::kInvalidArgument, "client or group required");
    }
    if (exclusiveArg == nullptr || (*exclusiveArg != "0" && *exclusiveArg != "1")) {
        return makeErrorReply(request, control::code::kInvalidArgument, "exclusive must be 0 or 1");
    }
    if (clientArg != nullptr && !isClientIdFormat(*clientArg)) {
        return makeErrorReply(request, control::code::kInvalidArgument, "client must be a uuid");
    }
    if (groupArg != nullptr && !isGroupIdFormat(*groupArg)) {
        return makeErrorReply(request, control::code::kInvalidArgument, "group must be a gid");
    }
    if (clientArg != nullptr && settings_.findClient(*clientArg) == nullptr) {
        return makeErrorReply(request, protocol::code::kNotFound, "unknown client");
    }
    if (groupArg != nullptr && !isConfigGroup(*groupArg)) {
        return makeErrorReply(request, protocol::code::kNotFound, "unknown group");
    }

    RoutingSendTo sendTo;
    sendTo.senderId = session->clientId;
    if (clientArg != nullptr) sendTo.targetClientId = *clientArg;
    if (groupArg != nullptr) sendTo.targetGroupId = *groupArg;
    sendTo.isExclusive = *exclusiveArg == "1";
    core_.setSendTo(sendTo);
    return protocol::makeResponse(request, protocol::code::kOk);
}

protocol::Frame ServerCommands::handleSendStop(control::ConnectionId connectionId, const protocol::Frame& request) {
    const control::Session* session = registry_.findSessionByConnection(connectionId);
    if (session == nullptr) return makeErrorReply(request, control::code::kNoSession, kNoSessionMessage);
    core_.clearSendTo(session->clientId);
    return protocol::makeResponse(request, protocol::code::kOk);
}

protocol::Frame ServerCommands::handleAlarm(control::ConnectionId connectionId, const protocol::Frame& request) {
    const control::Session* session = registry_.findSessionByConnection(connectionId);
    if (session == nullptr) return makeErrorReply(request, control::code::kNoSession, kNoSessionMessage);
    if (!session->isKnown) return makeErrorReply(request, protocol::code::kForbidden, "unknown client");

    const std::string* clientArg = request.getArg("client");
    if (clientArg == nullptr) return makeErrorReply(request, control::code::kInvalidArgument, "client required");
    const std::string* durationArg = request.getArg("duration");
    const std::optional<std::uint32_t> durationSeconds =
        durationArg != nullptr ? parseBoundedNumber(*durationArg, kMaxAlarmSeconds) : std::nullopt;
    if (!durationSeconds) return makeErrorReply(request, control::code::kInvalidArgument, "duration must be 0..60");
    if (!isClientIdFormat(*clientArg)) return makeErrorReply(request, control::code::kInvalidArgument, "client must be a uuid");
    if (settings_.findClient(*clientArg) == nullptr) return makeErrorReply(request, protocol::code::kNotFound, "unknown client");
    const control::Session* targetSession = registry_.findSession(*clientArg);
    if (targetSession == nullptr || !targetSession->connectionId) {
        return makeErrorReply(request, protocol::code::kTargetOffline, "target not connected");
    }

    protocol::Frame alarmRequest;
    alarmRequest.command = "ALARM";
    alarmRequest.commandClass = 4;
    alarmRequest.commandId = 3;
    alarmRequest.args = {{"from", session->clientId}, {"duration", std::to_string(*durationSeconds)}};
    // The sender's answer does not wait for the target's response.
    link_.sendRequest(*targetSession->connectionId, std::move(alarmRequest), [](std::optional<protocol::Frame>) {});
    return protocol::makeResponse(request, protocol::code::kOk);
}

bool ServerCommands::isConfigGroup(const std::string& groupId) const {
    return std::ranges::any_of(settings_.groups, [&](const GroupEntry& group) { return group.id == groupId; });
}

std::vector<std::string> ServerCommands::getMemberGroupIds(const std::string& clientId) const {
    std::vector<std::string> memberGroupIds;
    for (const GroupEntry& group : settings_.groups) {
        if (std::ranges::find(group.members, clientId) != group.members.end()) memberGroupIds.push_back(group.id);
    }
    return memberGroupIds;
}

protocol::Frame ServerCommands::makeStateResponse(const protocol::Frame& request, std::uint32_t responseCode,
                                                  const std::string& clientId, control::StateKind kind,
                                                  const std::string& errorMessage) const {
    protocol::Frame response = protocol::makeResponse(request, responseCode);
    if (!errorMessage.empty()) response.args.emplace_back("error", errorMessage);
    const std::vector<std::string> memberGroupIds = getMemberGroupIds(clientId);
    std::string joinedGroupIds;
    for (const std::string& groupId : memberGroupIds) joinedGroupIds += (joinedGroupIds.empty() ? "" : ",") + groupId;
    response.args.emplace_back("groups", joinedGroupIds);
    for (const std::string& groupId : memberGroupIds) {
        const GroupState groupState = stateDb_.getGroupState(clientId, groupId);
        const bool isSet = kind == control::StateKind::Mute ? groupState.mute : groupState.deaf;
        response.args.emplace_back("groups." + groupId + "." + getStateKey(kind), isSet ? "1" : "0");
    }
    return response;
}
