#include "client/TrayMenuModel.hpp"

#include "client/MediaMuteRule.hpp"

#include <algorithm>

namespace {

TrayMenuItem makeItem(TrayActionType actionType, std::string text, std::string targetId, bool isEnabled) {
    TrayMenuItem item;
    item.actionType = actionType;
    item.text = std::move(text);
    item.targetId = std::move(targetId);
    item.isEnabled = isEnabled;
    return item;
}

TrayMenuItem makeCheckItem(TrayActionType actionType, std::string text, std::string targetId, bool isChecked,
                           bool isEnabled) {
    TrayMenuItem item = makeItem(actionType, std::move(text), std::move(targetId), isEnabled);
    item.isCheckable = true;
    item.isChecked = isChecked;
    return item;
}

std::string getDisplayName(const std::string& name, const std::string& id) { return name.empty() ? id : name; }

// Returns the display name of the talk target, like "group Stage" or "Director".
std::string getTalkTargetName(const ClientAppState& state, const SendToTarget& target) {
    if (target.groupId) {
        for (const ClientGroupState& group : state.groups) {
            if (group.id == *target.groupId) return "group " + getDisplayName(group.name, group.id);
        }
        return "group " + *target.groupId;
    }
    for (const ClientPeer& peer : state.clients) {
        if (peer.id == *target.clientId) return getDisplayName(peer.name, peer.id);
    }
    return *target.clientId;
}

} // namespace

TrayMenuModel buildTrayMenuModel(const ClientAppState& state, bool isExclusiveTalk) {
    const bool isConnected = state.connectionState == ClientConnectionState::Registered;
    const bool isTalking = state.sendTo.target.has_value() && !state.sendTo.errorCode;
    const bool isMuted = isMediaMuted(state.groups, state.sendTo);
    TrayMenuModel model;

    const std::string clientName = state.name.empty() ? "interkom" : state.name;
    if (state.isAudioFailed) {
        model.iconKind = TrayIconKind::Disconnected;
        model.statusText = clientName + ": audio device lost";
    } else if (!isConnected) {
        model.iconKind = TrayIconKind::Disconnected;
        model.statusText = clientName + ": " + getConnectionName(state.connectionState);
    } else if (isTalking) {
        model.iconKind = TrayIconKind::Talking;
        model.statusText = clientName + ": talking to " + getTalkTargetName(state, *state.sendTo.target);
    } else if (isMuted) {
        model.iconKind = TrayIconKind::Muted;
        model.statusText = clientName + ": connected, muted";
    } else {
        model.iconKind = TrayIconKind::Connected;
        model.statusText = clientName + ": connected";
    }

    for (const ClientGroupState& group : state.groups) {
        model.groupMenus.push_back(TrayGroupMenu{
            .title = getDisplayName(group.name, group.id),
            .mute = makeCheckItem(TrayActionType::MuteGroup, "Mute", group.id, group.isMuted, isConnected),
            .deaf = makeCheckItem(TrayActionType::DeafGroup, "Deaf", group.id, group.isDeaf, isConnected),
        });
    }
    const bool hasGroups = !state.groups.empty();
    const bool isAllMuted =
        hasGroups && std::all_of(state.groups.begin(), state.groups.end(), [](const auto& group) { return group.isMuted; });
    const bool isAllDeaf =
        hasGroups && std::all_of(state.groups.begin(), state.groups.end(), [](const auto& group) { return group.isDeaf; });
    model.muteAll = makeCheckItem(TrayActionType::MuteAll, "Mute all", "", isAllMuted, isConnected);
    model.deafAll = makeCheckItem(TrayActionType::DeafAll, "Deaf all", "", isAllDeaf, isConnected);

    const std::optional<SendToTarget>& talkTarget = isTalking ? state.sendTo.target : std::nullopt;
    for (const ClientGroupState& group : state.groups) {
        const bool isChecked = talkTarget && talkTarget->groupId == group.id;
        model.talkItems.push_back(makeCheckItem(TrayActionType::TalkGroup, "Group " + getDisplayName(group.name, group.id),
                                                group.id, isChecked, isConnected));
    }
    for (const ClientPeer& peer : state.clients) {
        const bool isChecked = talkTarget && talkTarget->clientId == peer.id;
        model.talkItems.push_back(
            makeCheckItem(TrayActionType::TalkClient, getDisplayName(peer.name, peer.id), peer.id, isChecked, isConnected));
        model.alarmItems.push_back(makeItem(TrayActionType::Alarm, getDisplayName(peer.name, peer.id), peer.id, isConnected));
    }
    model.exclusiveTalk = makeCheckItem(TrayActionType::ToggleExclusive, "Exclusive talk", "", isExclusiveTalk, true);
    model.stopTalking = makeItem(TrayActionType::StopTalking, "Stop talking", "", isConnected && state.sendTo.target);

    model.volume = makeItem(TrayActionType::Volume, "Volume... (" + std::to_string(state.volumePercent) + "%)", "", true);
    model.gain = makeItem(TrayActionType::Gain, "Gain... (" + std::to_string(state.gainPercent) + "%)", "", true);
    model.quit = makeItem(TrayActionType::Quit, "Quit", "", true);
    return model;
}
