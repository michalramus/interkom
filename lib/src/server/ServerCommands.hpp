#pragma once

#include "config/ServerConfigFile.hpp"
#include "control/ControlServer.hpp"
#include "control/SessionRegistry.hpp"
#include "protocol/Frame.hpp"
#include "server/ServerCore.hpp"
#include "state/StateDb.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

// Server side of the audio state and talk commands. Control thread only.
class ServerCommands {
public:
    using ClockFunction = std::function<control::SteadyTime()>;
    using LogFunction = std::function<void(const std::string& line)>;

    ServerCommands(control::ControlLink& link, control::SessionRegistry& registry, const ServerSettings& settings,
                   StateDb& stateDb, ServerCore& core, ClockFunction clock, LogFunction writeLog = {});

    // The response to a command of class 2 or 4, or nothing when the request is not one of them.
    std::optional<protocol::Frame> onRequest(control::ConnectionId connectionId, const protocol::Frame& request);
    // Sets a client's mute or deaf state at the server and sends it to the client until answered; 0, 404 or 500.
    std::uint32_t requestClientState(const std::string& clientId, control::StateKind kind,
                                     const std::optional<std::string>& groupId, bool value);
    // Sends SET-VOLUME or SET-GAIN once; false when the client is not connected or the percent is not 0..200.
    bool requestClientVolume(const std::string& clientId, int volumePercent);
    bool requestClientGain(const std::string& clientId, int gainPercent);
    // Drops pending state slots of clients and groups the reloaded settings no longer have.
    void onSettingsReloaded();
    // Resends pending server requests and drops the ones whose session ended.
    void onTick();

private:
    // Client, state kind and group; no group is the all-groups slot.
    using StateSlotKey = std::tuple<std::string, control::StateKind, std::optional<std::string>>;
    // The newest unconfirmed S->C mute/deaf command of one slot.
    struct StateSlot {
        std::uint64_t sessionNumber = 0;
        bool value = false;
        std::uint64_t slotNumber = 0; // only responses to attempts of this slot number count
        control::SteadyTime lastSentTime{};
    };

    protocol::Frame handleStateCommand(control::ConnectionId connectionId, const protocol::Frame& request,
                                       control::StateKind kind, bool value);
    protocol::Frame handleSendTo(control::ConnectionId connectionId, const protocol::Frame& request);
    protocol::Frame handleSendStop(control::ConnectionId connectionId, const protocol::Frame& request);
    // Sends a not retried percent request; a refusal is only logged.
    bool sendPercentRequest(const std::string& clientId, const char* command, std::uint32_t commandId, const char* key,
                            int percent);
    protocol::Frame handleAlarm(control::ConnectionId connectionId, const protocol::Frame& request);
    bool isConfigGroup(const std::string& groupId) const;
    // The client's groups in config order.
    std::vector<std::string> getMemberGroupIds(const std::string& clientId) const;
    // A response carrying the client's state of this kind for all its groups.
    protocol::Frame makeStateResponse(const protocol::Frame& request, std::uint32_t responseCode, const std::string& clientId,
                                      control::StateKind kind, const std::string& errorMessage = {}) const;
    // Replaces the overlapping slots of this state with a new one and sends its first attempt.
    void placeStateSlot(const control::Session& session, control::StateKind kind, const std::optional<std::string>& groupId,
                        bool value);
    // Turns a pending all-groups slot into one slot per member group.
    void splitAllGroupsSlot(const std::string& clientId, control::StateKind kind);
    // Drops the slots of the groups a client command was applied to.
    void dropStateSlots(const std::string& clientId, control::StateKind kind, const std::vector<std::string>& groupIds);
    void sendStateAttempt(const StateSlotKey& slotKey, StateSlot& slot, control::ConnectionId connectionId);

    control::ControlLink& link_;
    control::SessionRegistry& registry_;
    const ServerSettings& settings_;
    StateDb& stateDb_;
    ServerCore& core_;
    ClockFunction clock_;
    LogFunction writeLog_;
    std::map<StateSlotKey, StateSlot> stateSlots_;
    std::uint64_t nextSlotNumber_ = 1;
    // Response callbacks check it so they do nothing after this object is gone.
    std::shared_ptr<bool> lifetimeToken_ = std::make_shared<bool>(true);
};
