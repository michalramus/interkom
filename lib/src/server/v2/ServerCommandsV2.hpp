#pragma once

#include "config/ServerConfigV2.hpp"
#include "control/RequestSender.hpp"
#include "control/UdpControlServer.hpp"
#include "server/v2/RoutingV2.hpp"
#include "server/v2/SessionTableV2.hpp"
#include "state/KeyStateDb.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace v2 {

// What ServerCommandsV2 needs from the outside world; empty functions get the real ones.
struct ServerCommandsV2Options {
    std::function<control::SteadyTime()> getNow;
    std::function<StateTime()> getStateNow; // unknown client timestamps
    std::function<void(const std::string& line)> writeLog;
    LastRtpTimeFunction getLastRtpTime; // when the client's latest accepted RTP packet came in
    std::uint16_t serverRtpPort = 0;    // 0 means the config's rtpPort
    std::chrono::milliseconds onlineWindow{5000}; // a client without any datagram for this long is offline
    // Runs a task after the current request was answered; empty runs it at once.
    std::function<void(std::function<void()> task)> post;
    std::string configPath; // server.hcl, for RELOAD, ADD-KEY and REMOVE-KEY
    std::function<void()> markConfigSeen; // after a RELOAD or key edit, so the file watch skips that file; may be empty
    DocumentSaveFunction saveConfigDocument; // how key edits save server.hcl; empty saves the file
};

// Handles v2 requests from clients: sessions, key state, config and alarms. Control thread only.
// Reloads replace the settings in place; never keep references into them across a reload.
class ServerCommandsV2 : public control::PeerHandler {
public:
    ServerCommandsV2(ServerSettings& settings, KeyStateDb& keyStateDb, control::RequestSender& requestSender,
                     ServerCommandsV2Options options = {});

    std::optional<protocol::Frame> onRequest(const control::PeerRef& peer, const protocol::Frame& request) override;
    std::optional<control::PeerRef> getSessionPeer(const control::SessionKey& session) const override;
    void onFrameIdsWrapped() override;
    // Ends expired sessions and sends TALKERS whose list changed with who is online.
    void onTick() override;

    const SessionTableV2& getSessionTable() const { return sessionTable_; }
    // The mix rules applied to every session right now.
    RoutingV2 buildRouting() const;
    // Called after anything that may change the mix: sessions, key state, online state.
    void setRoutingChangedCallback(std::function<void()> onRoutingChanged) { onRoutingChanged_ = std::move(onRoutingChanged); }
    // Loads and validates the config file; on success applies it and sends CONF-CHG to every session. Returns the error if invalid.
    std::optional<std::string> reloadSettings();
    // Sends SET-VOLUME to the client's session; false without session.
    bool sendSetVolume(const std::string& clientName, std::uint32_t volumePercent);
    // Sends SET-GAIN to the client's session; false without session.
    bool sendSetGain(const std::string& clientName, std::uint32_t gainPercent);
    // Admin key state changes: applied at once, then sent as an S->C state command if the client has a session.
    std::optional<KeyStateError> setAdminHear(const std::string& clientName, const std::string& target, bool isHearing);
    std::optional<KeyStateError> setAdminTalk(const std::string& clientName, const std::string& target, bool isTalking);
    std::optional<KeyStateError> stopAdminTalkAll(const std::string& clientName);
    std::optional<KeyStateError> setAdminListenVolume(const std::string& clientName, const std::string& target, int volumePercent);

private:
    using Args = std::vector<std::pair<std::string, std::string>>;

    protocol::Frame handleRegister(const control::PeerRef& peer, const protocol::Frame& request);
    using KeysByClientId = std::map<std::string, std::vector<ClientKey>>;
    // Names one admin slot: client id, kind and target; an empty target is the all-targets talk slot.
    using AdminSlotKey = std::tuple<std::string, StateKind, std::string>;
    // The pending S->C state command of one slot.
    struct AdminSlot {
        control::RequestHandle requestHandle = 0;
        std::uint64_t slotSerial = 0;
        std::optional<protocol::Frame> heldRequest; // a target talk waiting for the all-targets slot, not sent yet
    };
    using KeyStateChange = std::function<std::optional<KeyStateError>()>;

    protocol::Frame handleReload(const protocol::Frame& request);
    protocol::Frame handleKeyEdit(const SessionV2& session, const protocol::Frame& request);
    protocol::Frame handleAlarm(const SessionV2& session, const protocol::Frame& request);
    // Sends a device command with one percent arg; false without session.
    bool sendDeviceCommand(const std::string& clientName, const char* command, std::uint32_t commandId, const char* argName,
                           std::uint32_t percent);
    // Applies an admin change and sends it as the state command with this id; an empty target means every key.
    std::optional<KeyStateError> applyAdminChange(const std::string& clientName, StateKind kind, const std::string& target,
                                                  std::uint32_t commandId, const Args& extraArgs, const KeyStateChange& change);
    // Adds the key state to the request, sends it and keeps it as the slot's pending command.
    void sendAdminRequest(const control::SessionKey& session, const AdminSlotKey& slotKey, protocol::Frame request);
    // Sends the client's held target talk slots.
    void sendHeldTalkSlots(const std::string& clientId);
    // Ends the server's pending slot, if any, without waiting for its response.
    void dropAdminSlot(const AdminSlotKey& slotKey);
    void dropClientAdminSlots(const std::string& clientId);
    protocol::Frame handleBye(const SessionV2& session, const protocol::Frame& request);
    protocol::Frame handleStateCommand(const SessionV2& session, const protocol::Frame& request);
    void endSession(const SessionV2& session);
    Args getKeyStateArgs(const std::string& clientId) const;
    // A response with the client's full key state; error codes add the message.
    protocol::Frame makeKeyStateResponse(const protocol::Frame& request, const std::string& clientId, std::uint32_t responseCode,
                                         std::string message) const;
    Args getClientConfigArgs(const SessionV2& session) const;
    // Sends TALKERS to every session whose list changed, or to this one in any case.
    void sendChangedTalkers(const std::string& forcedClientId = {});
    void notifyRoutingChanged();
    // The key state of every session's client right now.
    KeysByClientId getSessionKeys() const;
    // Replaces the settings, cleans up the state, raises keysRev where keys changed and sends CONF-CHG to every session.
    void applySettings(ServerSettings newSettings, const KeysByClientId& previousKeys);
    // Logs every restart-only field that differs and keeps its old value in the new settings.
    void keepRestartOnlyFields(ServerSettings& newSettings) const;
    void sendConfChg(const SessionV2& session);

    ServerSettings& settings_;
    KeyStateDb& keyStateDb_;
    control::RequestSender& requestSender_;
    ServerCommandsV2Options options_;
    SessionTableV2 sessionTable_;
    std::map<std::string, std::vector<TalkerRecord>> sentTalkersByClientId_;
    std::function<void()> onRoutingChanged_;
    std::map<AdminSlotKey, AdminSlot> adminSlots_;
    std::uint64_t nextSlotSerial_ = 1;
};

} // namespace v2
