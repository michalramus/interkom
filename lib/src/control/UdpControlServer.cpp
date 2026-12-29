#include "control/UdpControlServer.hpp"

#include <algorithm>
#include <iostream>
#include <memory>
#include <utility>
#include <vector>

namespace control {

namespace {

// The session a request names, if it carries both clientId and instance.
std::optional<SessionKey> findSessionKey(const protocol::Frame& request) {
    const std::string* clientId = request.getArg("clientId");
    const std::string* instance = request.getArg("instance");
    if (clientId == nullptr || instance == nullptr) return std::nullopt;
    return SessionKey{*clientId, *instance};
}

} // namespace

UdpControlServer::UdpControlServer(asio::io_context& ioContext, UdpControlServerConfig config)
    : ioContext_(ioContext), config_(std::move(config)), socket_(ioContext), tickTimer_(ioContext), pollTimer_(ioContext),
      cache_(config_.cache), nextFrameId_(config_.firstFrameId) {}

UdpControlServer::~UdpControlServer() {
    stop();
}

void UdpControlServer::start(PeerHandler& handler) {
    handler_ = &handler;
    isStopped_ = false;
    asio::ip::udp::endpoint endpoint(asio::ip::make_address(config_.bindAddress), config_.controlPort);
    socket_.open(endpoint.protocol());
    socket_.bind(endpoint);
    if (config_.isWebSocketEnabled) {
        ControlServerConfig webSocketConfig;
        webSocketConfig.bindAddress = config_.bindAddress;
        webSocketConfig.controlPort = socket_.local_endpoint().port();
        webSocketConfig.tickInterval = config_.tickInterval;
        webSocketServer_ = std::make_unique<ControlServer>(ioContext_, webSocketConfig);
        webSocketServer_->startWebSocketOnly(*this, protocol::kMaxDatagramBytes);
    }
    receiveNext();
    scheduleTick();
    schedulePoll();
}

void UdpControlServer::stop() {
    if (isStopped_) return;
    isStopped_ = true;
    asio::error_code ignoredError;
    socket_.close(ignoredError);
    tickTimer_.cancel();
    pollTimer_.cancel();
    if (webSocketServer_) webSocketServer_->stop();
    endAllPendingRequests();
}

// Calls every pending callback with nothing, like dropSessionRequests does.
void UdpControlServer::endAllPendingRequests() {
    std::vector<RequestHandle> pendingHandles;
    for (const auto& [pendingHandle, pendingRequest] : pendingRequests_) pendingHandles.push_back(pendingHandle);
    for (RequestHandle pendingHandle : pendingHandles) finishRequest(pendingHandle, std::nullopt);
    requestHandlesByFrameId_.clear();
}

std::uint16_t UdpControlServer::getLocalPort() const {
    return socket_.local_endpoint().port();
}

SteadyTime UdpControlServer::getNow() const {
    return config_.getNow ? config_.getNow() : std::chrono::steady_clock::now();
}

void UdpControlServer::receiveNext() {
    socket_.async_receive_from(asio::buffer(receiveBuffer_), senderEndpoint_, [this](asio::error_code receiveError, std::size_t byteCount) {
        if (isStopped_ || receiveError == asio::error::operation_aborted) return;
        if (!receiveError) handleMessage(senderEndpoint_, std::string_view(receiveBuffer_.data(), byteCount));
        receiveNext();
    });
}

void UdpControlServer::scheduleTick() {
    if (isStopped_) return;
    tickTimer_.expires_after(config_.tickInterval);
    tickTimer_.async_wait([this](asio::error_code waitError) {
        if (isStopped_ || waitError) return;
        cache_.dropExpired(getNow());
        if (handler_ != nullptr) handler_->onTick();
        scheduleTick();
    });
}

void UdpControlServer::schedulePoll() {
    if (isStopped_) return;
    pollTimer_.expires_after(config_.pollInterval);
    pollTimer_.async_wait([this](asio::error_code waitError) {
        if (isStopped_ || waitError) return;
        checkPendingRequests(getNow());
        schedulePoll();
    });
}

void UdpControlServer::onWebSocketMessage(ConnectionId connectionId, std::string text) {
    handleMessage(WebSocketPeer{connectionId}, text);
}

void UdpControlServer::onWebSocketClosed(ConnectionId connectionId) {
    if (handler_ != nullptr && !isStopped_) handler_->onPeerClosed(WebSocketPeer{connectionId});
}

void UdpControlServer::handleMessage(const PeerRef& peer, std::string_view text) {
    if (isUdpPeer(peer) && !protocol::hasRaptorPrefix(text)) return;
    protocol::DecodeResult decodedFrame = protocol::decodeDatagram(text);
    if (!decodedFrame.isOk()) {
        if (decodedFrame.error->isAnswerable()) sendText(peer, protocol::encodeV2(protocol::makeErrorResponseV2(*decodedFrame.error)));
        return;
    }
    if (decodedFrame.frame->isResponse()) {
        handleResponse(peer, std::move(*decodedFrame.frame));
        return;
    }
    handleRequest(peer, *decodedFrame.frame);
}

void UdpControlServer::handleRequest(const PeerRef& peer, const protocol::Frame& request) {
    const protocol::CommandInfoV2* commandInfo = protocol::findCommandV2(request.commandClass, request.commandId);
    if (commandInfo == nullptr || !commandInfo->isAcceptedFrom(protocol::Side::Client)) {
        protocol::Frame response = protocol::makeResponse(request, protocol::code::kUnknownCommand);
        response.args.emplace_back("error", "not accepted from a client");
        sendText(peer, protocol::encodeV2(response));
        return;
    }
    SteadyTime now = getNow();
    std::optional<SessionKey> session = findSessionKey(request);
    CacheOwner cacheOwner = session ? CacheOwner(*session) : CacheOwner(peer);
    if (std::optional<std::string> cachedResponse = cache_.findResponse(cacheOwner, request.frameId, now)) {
        sendText(peer, std::move(*cachedResponse));
        return;
    }
    std::optional<protocol::Frame> response = handler_->onRequest(peer, request);
    if (!response || isStopped_) return;
    response->frameId = request.frameId;
    std::string responseText = protocol::encodeV2(*response);
    if (request.frameId != 0) cache_.storeResponse(cacheOwner, request.frameId, responseText, now);
    sendText(peer, std::move(responseText));
}

void UdpControlServer::handleResponse(const PeerRef& peer, protocol::Frame response) {
    auto handleIt = requestHandlesByFrameId_.find(response.frameId);
    if (handleIt == requestHandlesByFrameId_.end()) return;
    const PendingRequest& pendingRequest = pendingRequests_.at(handleIt->second);
    bool isSameCommand = response.commandClass == pendingRequest.request.commandClass && response.commandId == pendingRequest.request.commandId &&
                         response.command == pendingRequest.request.command;
    std::optional<PeerRef> sessionPeer = handler_->getSessionPeer(pendingRequest.session);
    bool isFromSessionPeer = peer == sessionPeer || std::find(pendingRequest.sentPeers.begin(), pendingRequest.sentPeers.end(), peer) != pendingRequest.sentPeers.end();
    if (!isSameCommand || !isFromSessionPeer) {
        ++ignoredResponseCount_;
        return;
    }
    finishRequest(handleIt->second, std::move(response));
}

RequestHandle UdpControlServer::sendRequest(const SessionKey& session, protocol::Frame request, DeliveryCallback onResponse) {
    const protocol::CommandInfoV2* commandInfo = protocol::findCommandV2(request.commandClass, request.commandId);
    protocol::Delivery delivery = commandInfo != nullptr ? commandInfo->delivery : protocol::Delivery::Once;
    return sendRequest(session, std::move(request), delivery, std::move(onResponse));
}

RequestHandle UdpControlServer::sendRequest(const SessionKey& session, protocol::Frame request, protocol::Delivery delivery,
                                            DeliveryCallback onResponse) {
    RequestHandle requestHandle = nextRequestHandle_++;
    std::optional<PeerRef> peer = handler_ != nullptr ? handler_->getSessionPeer(session) : std::nullopt;
    if (isStopped_ || !peer) {
        deferredHandles_.insert(requestHandle);
        asio::post(ioContext_, [this, requestHandle, onResponse = std::move(onResponse)] {
            if (deferredHandles_.erase(requestHandle) > 0) onResponse(std::nullopt);
        });
        return requestHandle;
    }
    // A newer latest message replaces the pending one of the same command.
    if (delivery == protocol::Delivery::Latest) {
        std::vector<RequestHandle> replacedHandles;
        for (const auto& [pendingHandle, pendingRequest] : pendingRequests_) {
            bool isSameCommand = pendingRequest.request.commandClass == request.commandClass && pendingRequest.request.commandId == request.commandId;
            if (pendingRequest.session == session && isSameCommand) replacedHandles.push_back(pendingHandle);
        }
        for (RequestHandle replacedHandle : replacedHandles) finishRequest(replacedHandle, std::nullopt);
    }
    SteadyTime now = getNow();
    request.responseCode.reset();
    PendingRequest& pendingRequest = pendingRequests_[requestHandle];
    pendingRequest.session = session;
    pendingRequest.request = std::move(request);
    pendingRequest.delivery = delivery;
    pendingRequest.onResponse = std::move(onResponse);
    pendingRequest.firstSendTime = now;
    transmitRequest(requestHandle, pendingRequest, *peer, now);
    return requestHandle;
}

void UdpControlServer::cancelRequest(RequestHandle requestHandle) {
    deferredHandles_.erase(requestHandle);
    auto pendingIt = pendingRequests_.find(requestHandle);
    if (pendingIt == pendingRequests_.end()) return;
    for (const SendAttempt& attempt : pendingIt->second.attempts) requestHandlesByFrameId_.erase(attempt.frameId);
    pendingRequests_.erase(pendingIt);
}

void UdpControlServer::dropSessionRequests(const SessionKey& session) {
    std::vector<RequestHandle> droppedHandles;
    for (const auto& [pendingHandle, pendingRequest] : pendingRequests_) {
        if (pendingRequest.session == session) droppedHandles.push_back(pendingHandle);
    }
    for (RequestHandle droppedHandle : droppedHandles) finishRequest(droppedHandle, std::nullopt);
}

std::uint32_t UdpControlServer::getLatestFrameId(RequestHandle requestHandle) const {
    auto pendingIt = pendingRequests_.find(requestHandle);
    if (pendingIt == pendingRequests_.end() || pendingIt->second.attempts.empty()) return 0;
    return pendingIt->second.attempts.back().frameId;
}

void UdpControlServer::acceptSessionInstance(const SessionKey& session) {
    cache_.acceptInstance(session);
}

void UdpControlServer::closePeer(const PeerRef& peer) {
    const auto* webSocketPeer = std::get_if<WebSocketPeer>(&peer);
    if (webSocketPeer != nullptr && webSocketServer_) webSocketServer_->closeConnection(webSocketPeer->connectionId);
}

void UdpControlServer::checkPendingRequests(SteadyTime now) {
    std::vector<RequestHandle> pendingHandles;
    pendingHandles.reserve(pendingRequests_.size());
    for (const auto& [pendingHandle, pendingRequest] : pendingRequests_) pendingHandles.push_back(pendingHandle);
    for (RequestHandle pendingHandle : pendingHandles) {
        auto pendingIt = pendingRequests_.find(pendingHandle);
        if (pendingIt == pendingRequests_.end()) continue;
        PendingRequest& pendingRequest = pendingIt->second;
        std::optional<PeerRef> peer = handler_->getSessionPeer(pendingRequest.session);
        bool isTimeLimited = pendingRequest.delivery == protocol::Delivery::Once || pendingRequest.delivery == protocol::Delivery::Resend;
        if (!peer || (isTimeLimited && now - pendingRequest.firstSendTime >= config_.requestTimeout)) {
            finishRequest(pendingHandle, std::nullopt);
            continue;
        }
        if (pendingRequest.delivery == protocol::Delivery::Once || now < pendingRequest.nextSendTime) continue;
        transmitRequest(pendingHandle, pendingRequest, *peer, now);
    }
}

// TCP does not lose frames, so a WebSocket peer gets a request again only after a move.
void UdpControlServer::transmitRequest(RequestHandle requestHandle, PendingRequest& pendingRequest, const PeerRef& peer, SteadyTime now) {
    bool isFirstSend = pendingRequest.attempts.empty();
    bool isMoved = pendingRequest.lastPeer != peer;
    pendingRequest.nextSendTime = now + config_.resendInterval;
    if (!isFirstSend && !isUdpPeer(peer) && !isMoved) return;
    if (isFirstSend || pendingRequest.delivery == protocol::Delivery::State) {
        while (!pendingRequest.attempts.empty() && now - pendingRequest.attempts.front().sendTime >= config_.attemptLifetime) {
            requestHandlesByFrameId_.erase(pendingRequest.attempts.front().frameId);
            pendingRequest.attempts.pop_front();
        }
        pendingRequest.request.frameId = takeFrameId();
        pendingRequest.attempts.push_back(SendAttempt{pendingRequest.request.frameId, now});
        requestHandlesByFrameId_[pendingRequest.request.frameId] = requestHandle;
    }
    pendingRequest.lastPeer = peer;
    if (std::find(pendingRequest.sentPeers.begin(), pendingRequest.sentPeers.end(), peer) == pendingRequest.sentPeers.end()) {
        pendingRequest.sentPeers.push_back(peer);
    }
    sendText(peer, protocol::encodeV2(pendingRequest.request));
}

void UdpControlServer::finishRequest(RequestHandle requestHandle, std::optional<protocol::Frame> response) {
    auto pendingIt = pendingRequests_.find(requestHandle);
    if (pendingIt == pendingRequests_.end()) return;
    DeliveryCallback onResponse = std::move(pendingIt->second.onResponse);
    for (const SendAttempt& attempt : pendingIt->second.attempts) requestHandlesByFrameId_.erase(attempt.frameId);
    pendingRequests_.erase(pendingIt);
    onResponse(std::move(response));
}

std::uint32_t UdpControlServer::takeFrameId() {
    std::uint32_t frameId = nextFrameId_;
    if (frameId != 0xFFFFFFFFu) {
        nextFrameId_ = frameId + 1;
        return frameId;
    }
    nextFrameId_ = 1;
    asio::post(ioContext_, [this] { endAllSessions(); });
    return frameId;
}

// Posted, because the wrap happens while a request is being sent.
void UdpControlServer::endAllSessions() {
    if (isStopped_) return;
    endAllPendingRequests();
    if (handler_ != nullptr) handler_->onFrameIdsWrapped();
}

void UdpControlServer::sendText(const PeerRef& peer, std::string text) {
    if (isStopped_) return;
    if (const auto* webSocketPeer = std::get_if<WebSocketPeer>(&peer)) {
        if (webSocketServer_) webSocketServer_->sendWebSocketText(webSocketPeer->connectionId, text);
        return;
    }
    auto sharedText = std::make_shared<std::string>(std::move(text));
    socket_.async_send_to(asio::buffer(*sharedText), std::get<asio::ip::udp::endpoint>(peer),
                          [sharedText](asio::error_code sendError, std::size_t) {
                              if (sendError && sendError != asio::error::operation_aborted) {
                                  std::cerr << "control send failed: " << sendError.message() << "\n";
                              }
                          });
}

} // namespace control
