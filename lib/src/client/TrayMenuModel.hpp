#pragma once

#include "client/ClientApp.hpp"

#include <string>
#include <vector>

// What a tray menu entry does when clicked.
enum class TrayActionType {
    MuteGroup,
    DeafGroup,
    MuteAll,
    DeafAll,
    TalkGroup,
    TalkClient,
    ToggleExclusive,
    StopTalking,
    Alarm,
    Volume,
    Gain,
    Quit,
};

// Which picture the tray icon shows.
enum class TrayIconKind { Disconnected, Connected, Muted, Talking };

// One clickable menu entry.
struct TrayMenuItem {
    TrayActionType actionType = TrayActionType::Quit;
    std::string text;
    std::string targetId; // group or client id, empty for the global entries
    bool isCheckable = false;
    bool isChecked = false;
    bool isEnabled = true;
};

// The Mute and Deaf entries of one group.
struct TrayGroupMenu {
    std::string title;
    TrayMenuItem mute;
    TrayMenuItem deaf;
};

// The whole tray menu, top to bottom, plus the icon.
struct TrayMenuModel {
    std::string statusText;
    TrayIconKind iconKind = TrayIconKind::Disconnected;
    std::vector<TrayGroupMenu> groupMenus;
    TrayMenuItem muteAll;
    TrayMenuItem deafAll;
    std::vector<TrayMenuItem> talkItems; // groups, then clients
    TrayMenuItem exclusiveTalk;
    TrayMenuItem stopTalking;
    std::vector<TrayMenuItem> alarmItems;
    TrayMenuItem volume;
    TrayMenuItem gain;
    TrayMenuItem quit;
};

// Builds the tray menu from a ClientApp state and the local "Exclusive talk" toggle.
TrayMenuModel buildTrayMenuModel(const ClientAppState& state, bool isExclusiveTalk);
