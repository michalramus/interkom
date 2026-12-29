#pragma once

#include "control/ControlServer.hpp"
#include "control/ControlTypes.hpp"
#include "control/PeerRef.hpp"
#include "control/ResponseCache.hpp"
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
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace control {

// Called with the response, or with nothing when the request failed, was replaced or its session is gone.
using DeliveryCallback = std::function<void(std::optional<protocol::Frame> response)>;
// Names one pending server request across its resends.
using RequestHandle = std::uint64_t;

// Receives v2 requests from UDP and WebSocket peers, all on the control thread.
class PeerHandler {
public:
    virtual ~PeerHandler() = default;
    // The response to send, or nothing to send none.
    virtual std::optional<protocol::Frame> onRequest(const PeerRef& peer, const protocol::Frame& request) = 0;
    // Where requests to the session go now, or nothing once the session is gone.
    virtual std::optional<PeerRef> getSessionPeer(const SessionKey& session) const = 0;
    // A WebSocket connection closed.
    virtual void onPeerClosed(const PeerRef&) {}
    // The frame ids ran out and restart at 1, so every session must end.
    virtual void onFrameIdsWrapped() {}
    // Called every tickInterval, e.g. for session expiry.
    virtual void onTick() {}
};

struct UdpControlServerConfig {
    std::string bindAddress = "0.0.0.0";
    std::uint16_t controlPort = 7700; // 0 picks a free port
    bool isWebSocketEnabled = true;   // WebSocket on TCP with the same port number
    std::chrono::milliseconds resendInterval{1000};
    std::chrono::milliseconds requestTimeout{5000}; // once and resend requests fail after this
    std::chrono::milliseconds pollInterval{50};     // how often pending requests are checked
    std::chrono::milliseconds tickInterval{1000};
    std::chrono::milliseconds attemptLifetime{15000}; // a state request forgets older frame ids
    std::uint32_t firstFrameId = 1;
    ResponseCacheConfig cache;
    std::function<SteadyTime()> getNow; // empty means the steady clock
};

// v2 control server: one UDP socket plus WebSocket on TCP; everything runs on the io_context's thread.
class UdpControlServer : private WebSocketMessageSink {
public:
    UdpControlServer(asio::io_context& ioContext, UdpControlServerConfig config);
    ~UdpControlServer() override;

    UdpControlServer(const UdpControlServer&) = delete;
    UdpControlServer& operator=(const UdpControlServer&) = delete;

    // Binds UDP (and TCP for WebSocket) and starts receiving; throws asio::system_error if binding fails.
    void start(PeerHandler& handler);
    // Ends every pending request with an empty callback.
    void stop();
    std::uint16_t getLocalPort() const;

    // Sends a request to a session with the delivery mode the command table lists.
    RequestHandle sendRequest(const SessionKey& session, protocol::Frame request, DeliveryCallback onResponse);
    // Sends a request to a session with an explicit delivery mode.
    RequestHandle sendRequest(const SessionKey& session, protocol::Frame request, protocol::Delivery delivery,
                              DeliveryCallback onResponse);
    // Stops resending a request; its callback is not called.
    void cancelRequest(RequestHandle requestHandle);
    // Ends every pending request to the session with an empty callback.
    void dropSessionRequests(const SessionKey& session);
    std::size_t getPendingRequestCount() const { return pendingRequests_.size(); }
    // The frame id of the request's latest send, or 0 if it is not pending.
    std::uint32_t getLatestFrameId(RequestHandle requestHandle) const;
    // How many responses were dropped for a wrong command name or a wrong sender.
    std::size_t getIgnoredResponseCount() const { return ignoredResponseCount_; }
    // The handler calls this once it accepted a REGISTER; a new instance drops the old instances' cached responses.
    void acceptSessionInstance(const SessionKey& session);
    // Closes a WebSocket peer; UDP peers have nothing to close.
    void closePeer(const PeerRef& peer);

private:
    struct SendAttempt {
        std::uint32_t frameId = 0;
        SteadyTime sendTime;
    };

    struct PendingRequest {
        SessionKey session;
        protocol::Frame request;
        protocol::Delivery delivery = protocol::Delivery::Once;
        DeliveryCallback onResponse;
        SteadyTime firstSendTime;
        SteadyTime nextSendTime;
        std::optional<PeerRef> lastPeer;
        std::vector<PeerRef> sentPeers; // every peer the request went to
        std::deque<SendAttempt> attempts; // oldest first
    };

    void onWebSocketMessage(ConnectionId connectionId, std::string text) override;
    void onWebSocketClosed(ConnectionId connectionId) override;

    SteadyTime getNow() const;
    void receiveNext();
    void scheduleTick();
    void schedulePoll();
    void handleMessage(const PeerRef& peer, std::string_view text);
    void handleRequest(const PeerRef& peer, const protocol::Frame& request);
    void handleResponse(const PeerRef& peer, protocol::Frame response);
    void checkPendingRequests(SteadyTime now);
    void transmitRequest(RequestHandle requestHandle, PendingRequest& pendingRequest, const PeerRef& peer, SteadyTime now);
    void endAllPendingRequests();
    void finishRequest(RequestHandle requestHandle, std::optional<protocol::Frame> response);
    std::uint32_t takeFrameId();
    void endAllSessions();
    void sendText(const PeerRef& peer, std::string text);

    asio::io_context& ioContext_;
    UdpControlServerConfig config_;
    asio::ip::udp::socket socket_;
    std::unique_ptr<ControlServer> webSocketServer_;
    asio::steady_timer tickTimer_;
    asio::steady_timer pollTimer_;
    PeerHandler* handler_ = nullptr;
    bool isStopped_ = true;
    std::array<char, 65536> receiveBuffer_{};
    asio::ip::udp::endpoint senderEndpoint_;
    ResponseCache cache_;
    std::uint32_t nextFrameId_;
    RequestHandle nextRequestHandle_ = 1;
    std::map<RequestHandle, PendingRequest> pendingRequests_;
    std::map<std::uint32_t, RequestHandle> requestHandlesByFrameId_;
    std::size_t ignoredResponseCount_ = 0;
    std::set<RequestHandle> deferredHandles_; // requests whose empty callback is posted but not yet called
};

} // namespace control
