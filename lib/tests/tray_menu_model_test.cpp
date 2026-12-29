// buildTrayMenuModel: entries, checked and enabled states, status text and icon from a ClientApp state.

#include "check.hpp"
#include "client/TrayMenuModel.hpp"

#include <string>

namespace {

ClientGroupState makeGroup(const std::string& id, const std::string& name, bool isMuted, bool isDeaf) {
    ClientGroupState group;
    group.id = id;
    group.name = name;
    group.isMuted = isMuted;
    group.isDeaf = isDeaf;
    return group;
}

ClientAppState makeConnectedState() {
    ClientAppState state;
    state.connectionState = ClientConnectionState::Registered;
    state.name = "beltpack";
    state.groups = {makeGroup("g1", "Stage", true, false), makeGroup("g2", "", false, true)};
    state.clients = {ClientPeer{.id = "c2", .name = "Director"}, ClientPeer{.id = "c3", .name = ""}};
    state.volumePercent = 80;
    state.gainPercent = 120;
    return state;
}

void groupMenusShowMuteAndDeaf() {
    const TrayMenuModel model = buildTrayMenuModel(makeConnectedState(), false);
    CHECK(model.groupMenus.size() == 2);
    CHECK(model.groupMenus[0].title == "Stage");
    CHECK(model.groupMenus[1].title == "g2");
    CHECK(model.groupMenus[0].mute.actionType == TrayActionType::MuteGroup);
    CHECK(model.groupMenus[0].mute.targetId == "g1");
    CHECK(model.groupMenus[0].mute.isCheckable && model.groupMenus[0].mute.isChecked);
    CHECK(!model.groupMenus[0].deaf.isChecked);
    CHECK(model.groupMenus[1].deaf.actionType == TrayActionType::DeafGroup);
    CHECK(model.groupMenus[1].deaf.isChecked && !model.groupMenus[1].mute.isChecked);
    CHECK(model.groupMenus[0].mute.isEnabled);
}

void allEntriesAreCheckedOnlyWhenEveryGroupIs() {
    ClientAppState state = makeConnectedState();
    CHECK(!buildTrayMenuModel(state, false).muteAll.isChecked);
    state.groups[1].isMuted = true;
    const TrayMenuModel model = buildTrayMenuModel(state, false);
    CHECK(model.muteAll.isChecked && model.muteAll.actionType == TrayActionType::MuteAll);
    CHECK(!model.deafAll.isChecked && model.deafAll.actionType == TrayActionType::DeafAll);
    state.groups.clear();
    CHECK(!buildTrayMenuModel(state, false).muteAll.isChecked);
}

void talkItemsListGroupsThenClients() {
    const TrayMenuModel model = buildTrayMenuModel(makeConnectedState(), false);
    CHECK(model.talkItems.size() == 4);
    CHECK(model.talkItems[0].actionType == TrayActionType::TalkGroup && model.talkItems[0].targetId == "g1");
    CHECK(model.talkItems[0].text == "Group Stage");
    CHECK(model.talkItems[2].actionType == TrayActionType::TalkClient && model.talkItems[2].targetId == "c2");
    CHECK(model.talkItems[2].text == "Director");
    CHECK(model.talkItems[3].text == "c3");
    for (const TrayMenuItem& item : model.talkItems) CHECK(item.isCheckable && !item.isChecked);
    CHECK(!model.stopTalking.isEnabled);
}

void activeTalkTargetIsChecked() {
    ClientAppState state = makeConnectedState();
    state.sendTo.target = SendToTarget{.clientId = "c2", .isExclusive = true};
    const TrayMenuModel model = buildTrayMenuModel(state, true);
    CHECK(model.talkItems[2].isChecked);
    CHECK(!model.talkItems[0].isChecked);
    CHECK(model.stopTalking.isEnabled && model.stopTalking.actionType == TrayActionType::StopTalking);
    CHECK(model.exclusiveTalk.isCheckable && model.exclusiveTalk.isChecked);
    CHECK(model.iconKind == TrayIconKind::Talking);
    CHECK(model.statusText == "beltpack: talking to Director");
}

void refusedTalkIsNotChecked() {
    ClientAppState state = makeConnectedState();
    state.sendTo.target = SendToTarget{.groupId = "g1"};
    state.sendTo.errorCode = 409;
    const TrayMenuModel model = buildTrayMenuModel(state, false);
    CHECK(!model.talkItems[0].isChecked);
    CHECK(model.iconKind != TrayIconKind::Talking);
}

void alarmItemsListClients() {
    const TrayMenuModel model = buildTrayMenuModel(makeConnectedState(), false);
    CHECK(model.alarmItems.size() == 2);
    CHECK(model.alarmItems[0].actionType == TrayActionType::Alarm && model.alarmItems[0].targetId == "c2");
    CHECK(model.alarmItems[0].text == "Director" && !model.alarmItems[0].isCheckable);
}

void levelsShowTheirPercent() {
    const TrayMenuModel model = buildTrayMenuModel(makeConnectedState(), false);
    CHECK(model.volume.text == "Volume... (80%)" && model.volume.actionType == TrayActionType::Volume);
    CHECK(model.gain.text == "Gain... (120%)" && model.gain.actionType == TrayActionType::Gain);
    CHECK(model.quit.actionType == TrayActionType::Quit && model.quit.isEnabled);
}

void disconnectedDisablesServerCommands() {
    ClientAppState state = makeConnectedState();
    state.connectionState = ClientConnectionState::Connecting;
    const TrayMenuModel model = buildTrayMenuModel(state, false);
    CHECK(model.iconKind == TrayIconKind::Disconnected);
    CHECK(model.statusText == "beltpack: reconnecting");
    CHECK(!model.groupMenus[0].mute.isEnabled && !model.muteAll.isEnabled && !model.deafAll.isEnabled);
    CHECK(!model.talkItems[0].isEnabled && !model.alarmItems[0].isEnabled);
    CHECK(model.volume.isEnabled && model.gain.isEnabled && model.exclusiveTalk.isEnabled);
}

void iconShowsMutedWhenEveryGroupIsMuted() {
    ClientAppState state = makeConnectedState();
    CHECK(buildTrayMenuModel(state, false).iconKind == TrayIconKind::Connected);
    CHECK(buildTrayMenuModel(state, false).statusText == "beltpack: connected");
    state.groups[1].isMuted = true;
    CHECK(buildTrayMenuModel(state, false).iconKind == TrayIconKind::Muted);
    CHECK(buildTrayMenuModel(state, false).statusText == "beltpack: connected, muted");
}

void unnamedClientShowsInterkom() {
    ClientAppState state = makeConnectedState();
    state.name.clear();
    CHECK(buildTrayMenuModel(state, false).statusText == "interkom: connected");
}

void audioFailureShowsDisconnectedIconAndStatus() {
    ClientAppState state = makeConnectedState();
    state.isAudioFailed = true;
    const TrayMenuModel model = buildTrayMenuModel(state, false);
    CHECK(model.iconKind == TrayIconKind::Disconnected);
    CHECK(model.statusText == "beltpack: audio device lost");
}

} // namespace

int main() {
    audioFailureShowsDisconnectedIconAndStatus();
    groupMenusShowMuteAndDeaf();
    allEntriesAreCheckedOnlyWhenEveryGroupIs();
    talkItemsListGroupsThenClients();
    activeTalkTargetIsChecked();
    refusedTalkIsNotChecked();
    alarmItemsListClients();
    levelsShowTheirPercent();
    disconnectedDisablesServerCommands();
    iconShowsMutedWhenEveryGroupIsMuted();
    unnamedClientShowsInterkom();
    return 0;
}
