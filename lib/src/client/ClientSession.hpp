#pragma once

#include "client/ClientEffectiveConfig.hpp"
#include "protocol/Frame.hpp"

#include <asio.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class ClientConfigFile;

enum class ClientConnectionState {
    Connecting,      // resolving, connecting or waiting to reconnect
    Registering,     // connected, REGISTER sent
    Registered,      // REGISTER answered 0
    VersionRejected, // REGISTER answered 505, waiting to retry
    Stopped,
};

// Where a SEND-TO goes: exactly one of clientId and groupId.
struct SendToTarget {
    std::optional<std::string> clientId;
    std::optional<std::string> groupId;
    bool isExclusive = false;

    bool operator==(const SendToTarget& other) const = default;
};

// The talk state the user holds and whether the server confirmed it.
struct SendToStatus {
    std::optional<SendToTarget> target; // empty = not talking
    bool isPending = false;              // a SEND-TO or SEND-STOP waits for its response
    std::optional<std::uint32_t> errorCode; // set when the server refused the last one
};

// What media needs to (re)start after each successful REGISTER.
struct RtpTarget {
    std::string serverIp;
    std::uint16_t serverRtpPort = 0;
    std::uint32_t ssrc = 0;
    std::string localIp; // the local IP of the control connection; RTP must leave from it
};

// Session events, all called on the io_context thread; the defaults do nothing.
class ClientSessionEvents {
public:
    virtual ~ClientSessionEvents() = default;
    virtual void onConnectionState(ClientConnectionState) {}
    virtual void onConfig(const ClientEffectiveConfig&) {}
    // The mute/deaf state of every group after it changed.
    virtual void onGroupStateChanged(const std::vector<ClientGroupState>&) {}
    virtual void onAlarm(const std::string& /*fromClientId*/, std::uint32_t /*durationSeconds*/) {}
    virtual void onVolume(std::uint32_t /*volumePercent*/) {}
    virtual void onGain(std::uint32_t /*gainPercent*/) {}
    virtual void onSendToState(const SendToStatus&) {}
    virtual void onRtpTarget(const RtpTarget&) {}
    virtual void onError(const std::string& /*message*/) {}
};

// What the session needs from client.hcl and the app, plus its timings.
struct ClientSessionConfig {
    std::string clientId;
    std::string link = "ethernet";
    std::string serverHost = "intercom.local";
    std::uint16_t serverPort = 7000;
    std::string clientType = "desktop";
    std::string appVersion = "2.0.0";
    std::optional<std::uint16_t> fixedRtpPort; // sent as rtpPort when client.hcl has fixedRtpPort = true
    std::chrono::milliseconds retryInterval{1000};      // retried commands
    std::chrono::milliseconds requestTimeout{5000};     // no response this long breaks the connection
    std::chrono::milliseconds reconnectDelay{1000};     // between connection attempts
    std::chrono::milliseconds versionRetryDelay{60000}; // after a 505 to REGISTER
    std::chrono::milliseconds tickInterval{50};         // how often timeouts, retries and pings are checked
    std::uint32_t initialFrameId = 0; // the first request gets the next id
    std::function<std::uint32_t()> makeRandomNumber; // SSRC and instance; empty gets a real one
};

// The client side of the RAPTOR control protocol: register, ping, reconnect, retried commands, server requests.
// Runs on a caller-owned io_context; the public commands may be called from any thread.
// Gotcha: destroy it only after the io_context stopped running.
class ClientSession {
public:
    ClientSession(asio::io_context& ioContext, ClientSessionConfig config, ClientSessionEvents& events,
                  ClientConfigFile* configFile = nullptr);
    ~ClientSession();

    ClientSession(const ClientSession&) = delete;
    ClientSession& operator=(const ClientSession&) = delete;

    // Starts connecting; reconnects forever until stop().
    void start();
    // Sends BYE if registered, closes after its response or the timeout, and stops reconnecting.
    void stop();
    // Mutes or unmutes one group, or all groups without a group id.
    void setMute(std::optional<std::string> groupId, bool isMuted);
    void setDeaf(std::optional<std::string> groupId, bool isDeaf);
    void startSendTo(SendToTarget target);
    void stopSendTo();
    void sendAlarm(std::string targetClientId, std::uint32_t durationSeconds);

    // The process instance sent in REGISTER.
    const std::string& getInstance() const { return instance_; }

private:
    enum class StateKind { Mute, Deaf };
    struct StateSlot;
    struct SendSlot;
    struct PendingRequest {
        std::function<void(const protocol::Frame&)> onResponse;
        std::chrono::steady_clock::time_point deadline;
    };

    // Connection.
    void connectNow();
    void onConnected();
    void scheduleReconnect(std::chrono::milliseconds delay);
    void breakConnection(const std::string& reason, std::chrono::milliseconds reconnectDelay);
    void closeSocket();
    void setConnectionState(ClientConnectionState state);
    void readNext();
    void handleLine(const std::string& line);
    void queueWrite(std::string bytes);
    void writeNext();
    void sendRequest(protocol::Frame request, std::function<void(const protocol::Frame&)> onResponse);
    void sendResponse(protocol::Frame response);
    void scheduleTick();
    void onTick();

    // Session.
    void sendRegister();
    void onRegisterResponse(const protocol::Frame& response);
    void sendPing();
    void onServerRequest(const protocol::Frame& request);
    std::uint32_t applyServerStateCommand(const protocol::Frame& request, StateKind kind, bool value);
    void applyServerConfig(ClientEffectiveConfig config);

    // Retried commands.
    void setStateCommand(StateKind kind, std::optional<std::string> groupId, bool value);
    void sendDueSlots();
    void sendStateSlot(StateKind kind, const std::string& slotKey);
    void onStateResponse(StateKind kind, std::uint32_t frameId, const protocol::Frame& response);
    bool isGroupCovered(StateKind kind, const std::string& groupId) const;
    void setLocalFlag(StateKind kind, const std::string& groupId, bool value);
    bool getLocalFlag(StateKind kind, const ClientGroupState& group) const;
    void setSendCommand(std::optional<SendToTarget> target);
    void sendSendSlot();
    void onSendResponse(std::uint32_t frameId, const protocol::Frame& response);
    void emitSendStatus();
    void emitGroupState();
    void makeDueAllSlots();

    std::uint32_t makeRandomNumber();
    std::string makeInstance();

    asio::io_context& ioContext_;
    ClientSessionConfig config_;
    ClientSessionEvents& events_;
    ClientConfigFile* configFile_;
    asio::ip::tcp::resolver resolver_;
    asio::ip::tcp::socket socket_;
    asio::steady_timer reconnectTimer_;
    asio::steady_timer tickTimer_;
    std::uint64_t connectionGeneration_ = 0; // stale async handlers compare against this
    ClientConnectionState connectionState_ = ClientConnectionState::Stopped;
    bool isRunning_ = false;
    bool isStopping_ = false;
    std::chrono::steady_clock::time_point connectDeadline_;
    std::array<char, 4096> readBuffer_{};
    protocol::LineSplitter lineSplitter_;
    std::deque<std::string> writeQueue_;
    bool isWriting_ = false;

    std::string instance_;
    std::uint32_t lastFrameId_ = 0;
    std::uint32_t ssrc_ = 0;
    std::map<std::uint32_t, PendingRequest> pendingRequests_;
    std::chrono::steady_clock::time_point nextPingTime_;
    bool isPingInFlight_ = false;

    ClientEffectiveConfig serverConfig_;
    std::map<StateKind, std::map<std::string, std::unique_ptr<StateSlot>>> stateSlots_; // key "" = all groups
    std::unique_ptr<SendSlot> sendSlot_;
    std::optional<SendToTarget> heldSendTo_;
    bool isSendToConfirmed_ = false;
    std::optional<std::uint32_t> sendErrorCode_;
};
