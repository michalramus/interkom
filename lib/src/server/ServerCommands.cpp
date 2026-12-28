#include "server/ServerCommands.hpp"

#include <algorithm>
#include <utility>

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

} // namespace

ServerCommands::ServerCommands(control::ControlLink&, control::SessionRegistry& registry, const ServerSettings& settings,
                               StateDb& stateDb, ServerCore& core, ClockFunction clock, LogFunction writeLog)
    : registry_(registry), settings_(settings), stateDb_(stateDb), core_(core), clock_(std::move(clock)),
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
    return std::nullopt;
}

protocol::Frame ServerCommands::handleStateCommand(control::ConnectionId connectionId, const protocol::Frame& request,
                                                   control::StateKind kind, bool value) {
    const control::Session* session = registry_.findSessionByConnection(connectionId);
    if (session == nullptr) return makeErrorReply(request, control::code::kNoSession, kNoSessionMessage);
    const std::string clientId = session->clientId;
    if (!session->isKnown) return makeStateResponse(request, protocol::code::kOk, clientId, kind);

    const std::vector<std::string> memberGroupIds = getMemberGroupIds(clientId);
    const std::string* groupArg = request.getArg("group");
    if (groupArg != nullptr && std::ranges::find(memberGroupIds, *groupArg) == memberGroupIds.end()) {
        const bool isConfigGroup = std::ranges::any_of(settings_.groups, [&](const GroupEntry& group) { return group.id == *groupArg; });
        return makeStateResponse(request, protocol::code::kNotFound, clientId, kind,
                                 isConfigGroup ? "not a member of the group" : "unknown group");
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
    if (saveError) {
        writeLog_("state: " + *saveError);
        return makeStateResponse(request, protocol::code::kInternalError, clientId, kind, "state not saved");
    }
    for (const std::string& groupId : appliedGroupIds) registry_.setHighestFrameId(clientId, kind, groupId, request.frameId);
    return makeStateResponse(request, protocol::code::kOk, clientId, kind);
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
