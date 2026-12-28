#include "client/ClientSession.hpp"

#include "config/ClientConfigFile.hpp"

#include <limits>
#include <random>

namespace {

using SteadyClock = std::chrono::steady_clock;

} // namespace

// The newest unconfirmed mute/deaf command of one slot.
struct ClientSession::StateSlot {
    bool value = false;
    std::vector<std::uint32_t> attemptFrameIds;
    SteadyClock::time_point nextAttemptTime;
};

// The newest unconfirmed SEND-TO (with a target) or SEND-STOP (without).
struct ClientSession::SendSlot {
    std::optional<SendToTarget> target;
    std::vector<std::uint32_t> attemptFrameIds;
    SteadyClock::time_point nextAttemptTime;
};

ClientSession::ClientSession(asio::io_context& ioContext, ClientSessionConfig config, ClientSessionEvents& events,
                             ClientConfigFile* configFile)
    : ioContext_(ioContext), config_(std::move(config)), events_(events), configFile_(configFile),
      resolver_(ioContext), socket_(ioContext), reconnectTimer_(ioContext), tickTimer_(ioContext),
      lastFrameId_(config_.initialFrameId) {
    instance_ = makeInstance();
}

ClientSession::~ClientSession() = default;

void ClientSession::start() {
    asio::post(ioContext_, [this] {
        if (isRunning_) return;
        isRunning_ = true;
        isStopping_ = false;
        scheduleTick();
        connectNow();
    });
}

void ClientSession::stop() {
    asio::post(ioContext_, [this] {
        if (!isRunning_ || isStopping_) return;
        isStopping_ = true;
        reconnectTimer_.cancel();
        if (connectionState_ != ClientConnectionState::Registered) {
            breakConnection("stopped", {});
            return;
        }
        protocol::Frame byeRequest;
        byeRequest.command = "BYE";
        byeRequest.commandClass = 1;
        byeRequest.commandId = 3;
        byeRequest.args = {{"clientId", config_.clientId}};
        sendRequest(std::move(byeRequest), [this](const protocol::Frame&) { breakConnection("stopped", {}); });
    });
}

std::uint32_t ClientSession::makeRandomNumber() {
    if (config_.makeRandomNumber) return config_.makeRandomNumber();
    static thread_local std::mt19937 randomEngine{std::random_device{}()};
    return std::uniform_int_distribution<std::uint32_t>{}(randomEngine);
}

std::string ClientSession::makeInstance() {
    constexpr char kHexDigits[] = "0123456789abcdef";
    std::string instanceText;
    for (int wordIndex = 0; wordIndex < 2; ++wordIndex) {
        std::uint32_t randomWord = makeRandomNumber();
        for (int digitIndex = 0; digitIndex < 8; ++digitIndex) {
            instanceText += kHexDigits[randomWord & 0xF];
            randomWord >>= 4;
        }
    }
    return instanceText;
}

void ClientSession::setConnectionState(ClientConnectionState state) {
    if (connectionState_ == state) return;
    connectionState_ = state;
    events_.onConnectionState(state);
}

void ClientSession::connectNow() {
    if (isStopping_) return;
    const std::uint64_t generation = ++connectionGeneration_;
    setConnectionState(ClientConnectionState::Connecting);
    connectDeadline_ = SteadyClock::now() + config_.requestTimeout;
    resolver_.async_resolve(
        config_.serverHost, std::to_string(config_.serverPort),
        [this, generation](const asio::error_code& error, const asio::ip::tcp::resolver::results_type& endpoints) {
            if (generation != connectionGeneration_) return;
            if (error) {
                breakConnection("resolve " + config_.serverHost + ": " + error.message(), config_.reconnectDelay);
                return;
            }
            asio::async_connect(socket_, endpoints,
                                [this, generation](const asio::error_code& connectError, const asio::ip::tcp::endpoint&) {
                                    if (generation != connectionGeneration_) return;
                                    if (connectError) {
                                        breakConnection("connect: " + connectError.message(), config_.reconnectDelay);
                                        return;
                                    }
                                    onConnected();
                                });
        });
}

void ClientSession::onConnected() {
    asio::error_code ignoredError;
    socket_.set_option(asio::ip::tcp::no_delay(true), ignoredError);
    lineSplitter_ = {};
    setConnectionState(ClientConnectionState::Registering);
    readNext();
    sendRegister();
}

void ClientSession::closeSocket() {
    asio::error_code ignoredError;
    resolver_.cancel();
    socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignoredError);
    socket_.close(ignoredError);
    writeQueue_.clear();
    isWriting_ = false;
    pendingRequests_.clear();
    isPingInFlight_ = false;
}

void ClientSession::breakConnection(const std::string& reason, std::chrono::milliseconds reconnectDelay) {
    ++connectionGeneration_;
    closeSocket();
    if (isStopping_) {
        isRunning_ = false;
        tickTimer_.cancel();
        reconnectTimer_.cancel();
        setConnectionState(ClientConnectionState::Stopped);
        return;
    }
    if (connectionState_ == ClientConnectionState::Registered || connectionState_ == ClientConnectionState::Registering) {
        events_.onError("connection lost: " + reason);
    }
    if (connectionState_ != ClientConnectionState::VersionRejected) setConnectionState(ClientConnectionState::Connecting);
    scheduleReconnect(reconnectDelay);
}

void ClientSession::scheduleReconnect(std::chrono::milliseconds delay) {
    reconnectTimer_.expires_after(delay);
    reconnectTimer_.async_wait([this](const asio::error_code& error) {
        if (!error) connectNow();
    });
}

void ClientSession::readNext() {
    const std::uint64_t generation = connectionGeneration_;
    socket_.async_read_some(asio::buffer(readBuffer_), [this, generation](const asio::error_code& error,
                                                                          std::size_t byteCount) {
        if (generation != connectionGeneration_) return;
        if (error) {
            breakConnection(error.message(), config_.reconnectDelay);
            return;
        }
        for (const auto& line : lineSplitter_.feed(std::string_view(readBuffer_.data(), byteCount))) {
            if (generation != connectionGeneration_) return;
            if (line.isTooLong) {
                sendResponse(protocol::makeErrorResponse(0, protocol::code::kFrameTooLong, "frame too long"));
                continue;
            }
            handleLine(line.text);
        }
        if (generation == connectionGeneration_) readNext();
    });
}

void ClientSession::queueWrite(std::string bytes) {
    writeQueue_.push_back(std::move(bytes));
    if (!isWriting_) writeNext();
}

void ClientSession::writeNext() {
    if (writeQueue_.empty()) {
        isWriting_ = false;
        return;
    }
    isWriting_ = true;
    const std::uint64_t generation = connectionGeneration_;
    asio::async_write(socket_, asio::buffer(writeQueue_.front()),
                      [this, generation](const asio::error_code& error, std::size_t) {
                          if (generation != connectionGeneration_) return;
                          if (error) {
                              breakConnection(error.message(), config_.reconnectDelay);
                              return;
                          }
                          writeQueue_.pop_front();
                          writeNext();
                      });
}

void ClientSession::sendRequest(protocol::Frame request, std::function<void(const protocol::Frame&)> onResponse) {
    if (lastFrameId_ == std::numeric_limits<std::uint32_t>::max()) {
        // Wrapping needs a new instance, which needs a new REGISTER; the request is dropped.
        lastFrameId_ = 0;
        instance_ = makeInstance();
        breakConnection("frame id wrapped", {});
        return;
    }
    request.frameId = ++lastFrameId_;
    pendingRequests_[request.frameId] = {std::move(onResponse), SteadyClock::now() + config_.requestTimeout};
    queueWrite(protocol::encode(request));
}

void ClientSession::sendResponse(protocol::Frame response) { queueWrite(protocol::encode(response)); }

void ClientSession::handleLine(const std::string& line) {
    protocol::DecodeResult decoded = protocol::decode(line);
    if (!decoded.isOk()) {
        if (decoded.error->isAnswerable()) sendResponse(protocol::makeErrorResponse(*decoded.error));
        return;
    }
    const protocol::Frame& frame = *decoded.frame;
    if (!frame.isResponse()) {
        onServerRequest(frame);
        return;
    }
    const auto pendingIterator = pendingRequests_.find(frame.frameId);
    if (pendingIterator == pendingRequests_.end()) return;
    auto onResponse = std::move(pendingIterator->second.onResponse);
    pendingRequests_.erase(pendingIterator);
    if (onResponse) onResponse(frame);
}

void ClientSession::scheduleTick() {
    tickTimer_.expires_after(config_.tickInterval);
    tickTimer_.async_wait([this](const asio::error_code& error) {
        if (error || !isRunning_) return;
        onTick();
        if (isRunning_) scheduleTick();
    });
}

void ClientSession::onTick() {
    const auto now = SteadyClock::now();
    if (connectionState_ == ClientConnectionState::Connecting && socket_.is_open() && now > connectDeadline_) {
        breakConnection("connect timed out", config_.reconnectDelay);
        return;
    }
    for (const auto& [frameId, pendingRequest] : pendingRequests_) {
        if (now > pendingRequest.deadline) {
            breakConnection("no response for " + std::to_string(config_.requestTimeout.count()) + " ms",
                            config_.reconnectDelay);
            return;
        }
    }
    if (connectionState_ != ClientConnectionState::Registered) return;
    if (!isPingInFlight_ && now >= nextPingTime_) sendPing();
}

void ClientSession::sendRegister() {
    ssrc_ = 0;
    while (ssrc_ == 0) ssrc_ = makeRandomNumber();
    protocol::Frame registerRequest;
    registerRequest.command = "REGISTER";
    registerRequest.commandClass = 1;
    registerRequest.commandId = 1;
    registerRequest.args = {{"type", config_.clientType}, {"clientId", config_.clientId}};
    if (config_.fixedRtpPort) registerRequest.args.emplace_back("rtpPort", std::to_string(*config_.fixedRtpPort));
    registerRequest.args.emplace_back("ssrc", std::to_string(ssrc_));
    registerRequest.args.emplace_back("link", config_.link);
    registerRequest.args.emplace_back("appVersion", config_.appVersion);
    registerRequest.args.emplace_back("instance", instance_);
    sendRequest(std::move(registerRequest), [this](const protocol::Frame& response) { onRegisterResponse(response); });
}

void ClientSession::onRegisterResponse(const protocol::Frame& response) {
    const std::uint32_t responseCode = *response.responseCode;
    if (responseCode == 409) {
        sendRegister();
        return;
    }
    if (responseCode == protocol::code::kVersionNotSupported) {
        const std::string* versionsText = response.getArg("versions");
        events_.onError("server does not support protocol version 1 (server versions: " +
                        (versionsText != nullptr ? *versionsText : std::string("?")) + ")");
        setConnectionState(ClientConnectionState::VersionRejected);
        breakConnection("version not supported", config_.versionRetryDelay);
        return;
    }
    if (responseCode != protocol::code::kOk) {
        const std::string* errorText = response.getArg("error");
        events_.onError("REGISTER refused: " + std::to_string(responseCode) +
                        (errorText != nullptr ? " " + *errorText : std::string()));
        breakConnection("register refused", config_.reconnectDelay);
        return;
    }
    RtpTarget rtpTarget;
    asio::error_code endpointError;
    rtpTarget.serverIp = socket_.remote_endpoint(endpointError).address().to_string();
    rtpTarget.localIp = socket_.local_endpoint(endpointError).address().to_string();
    if (const std::string* portText = response.getArg("serverRtpPort")) {
        const auto serverRtpPort = parseUint(*portText);
        if (serverRtpPort && *serverRtpPort <= 65535) rtpTarget.serverRtpPort = static_cast<std::uint16_t>(*serverRtpPort);
    }
    rtpTarget.ssrc = ssrc_;
    setConnectionState(ClientConnectionState::Registered);
    applyServerConfig(parseClientConfig(response));
    events_.onRtpTarget(rtpTarget);
    nextPingTime_ = SteadyClock::now() + std::chrono::milliseconds(serverConfig_.pingIntervalMs);
}

void ClientSession::sendPing() {
    protocol::Frame pingRequest;
    pingRequest.command = "PING";
    pingRequest.commandClass = 1;
    pingRequest.commandId = 2;
    pingRequest.args = {{"clientId", config_.clientId}};
    isPingInFlight_ = true;
    nextPingTime_ = SteadyClock::now() + std::chrono::milliseconds(serverConfig_.pingIntervalMs);
    sendRequest(std::move(pingRequest), [this](const protocol::Frame& response) {
        isPingInFlight_ = false;
        if (*response.responseCode == 440) breakConnection("no session", {});
    });
}

void ClientSession::applyServerConfig(ClientEffectiveConfig config) {
    serverConfig_ = std::move(config);
    events_.onConfig(serverConfig_);
}

void ClientSession::onServerRequest(const protocol::Frame& request) {
    sendResponse(protocol::makeResponse(request, protocol::code::kUnknownCommand));
}

void ClientSession::setMute(std::optional<std::string>, bool) {}
void ClientSession::setDeaf(std::optional<std::string>, bool) {}
void ClientSession::startSendTo(SendToTarget) {}
void ClientSession::stopSendTo() {}
void ClientSession::sendAlarm(std::string, std::uint32_t) {}
