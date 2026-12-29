#include "client/ClientSession.hpp"

#include "config/ClientConfigFile.hpp"

#include <algorithm>
#include <limits>
#include <random>

namespace {

using SteadyClock = std::chrono::steady_clock;

constexpr std::uint32_t kConflict = 409;
constexpr std::uint32_t kInvalidArgument = 422;
constexpr std::uint32_t kNoSession = 440;
constexpr std::uint32_t kInternalError = 500;
constexpr std::uint32_t kMaxPercent = 200;
constexpr std::uint32_t kMaxAlarmSeconds = 60;

protocol::Frame makeClientRequest(std::string command, std::uint32_t commandClass, std::uint32_t commandId) {
    protocol::Frame request;
    request.command = std::move(command);
    request.commandClass = commandClass;
    request.commandId = commandId;
    return request;
}

protocol::Frame makeErrorFrame(const protocol::Frame& request, std::uint32_t responseCode, std::string message) {
    protocol::Frame response = protocol::makeResponse(request, responseCode);
    response.args.emplace_back("error", std::move(message));
    return response;
}

// A message for a non-zero response, with its error text if any.
std::string describeRefusal(const protocol::Frame& response) {
    const std::string* errorText = response.getArg("error");
    return response.command + " refused: " + std::to_string(*response.responseCode) +
           (errorText != nullptr ? " " + *errorText : std::string());
}

bool hasFrameId(const std::vector<std::uint32_t>& frameIds, std::uint32_t frameId) {
    return std::ranges::find(frameIds, frameId) != frameIds.end();
}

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
    renewInstance();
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

std::string ClientSession::getInstance() const {
    const std::lock_guard<std::mutex> lock(instanceMutex_);
    return instance_;
}

void ClientSession::renewInstance() {
    std::string newInstance = makeInstance();
    const std::lock_guard<std::mutex> lock(instanceMutex_);
    instance_ = std::move(newInstance);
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
    isClosingAfterWrites_ = false;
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
    writeQueue_.push_back(std::make_shared<std::string>(std::move(bytes)));
    if (!isWriting_) writeNext();
}

void ClientSession::writeNext() {
    if (writeQueue_.empty()) {
        isWriting_ = false;
        if (isClosingAfterWrites_) breakConnection("closed by server", config_.reconnectDelay);
        return;
    }
    isWriting_ = true;
    const std::uint64_t generation = connectionGeneration_;
    // The handler owns the bytes, so closing the socket cannot free them under a running write.
    std::shared_ptr<const std::string> writingBytes = writeQueue_.front();
    asio::async_write(socket_, asio::buffer(*writingBytes),
                      [this, generation, writingBytes](const asio::error_code& error, std::size_t) {
                          if (generation != connectionGeneration_) return;
                          if (error) {
                              breakConnection(error.message(), config_.reconnectDelay);
                              return;
                          }
                          writeQueue_.pop_front();
                          writeNext();
                      });
}

std::uint32_t ClientSession::sendRequest(protocol::Frame request,
                                         std::function<void(const protocol::Frame&)> onResponse) {
    if (lastFrameId_ == std::numeric_limits<std::uint32_t>::max()) {
        // Wrapping needs a new instance, which needs a new REGISTER; the request is dropped.
        lastFrameId_ = 0;
        renewInstance();
        breakConnection("frame id wrapped", {});
        return 0;
    }
    request.frameId = ++lastFrameId_;
    pendingRequests_[request.frameId] = {std::move(onResponse), SteadyClock::now() + config_.requestTimeout};
    queueWrite(protocol::encode(request));
    return request.frameId;
}

void ClientSession::closeAfterWrites() {
    if (!isWriting_) {
        breakConnection("closed by server", config_.reconnectDelay);
        return;
    }
    isClosingAfterWrites_ = true;
}

void ClientSession::forgetAttempts(const std::vector<std::uint32_t>& attemptFrameIds) {
    for (std::uint32_t attemptFrameId : attemptFrameIds) pendingRequests_.erase(attemptFrameId);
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
    if (*frame.responseCode == kNoSession) {
        breakConnection("no session", {});
        return;
    }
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
    sendDueSlots();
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
    registerRequest.args.emplace_back("instance", getInstance());
    sendRequest(std::move(registerRequest), [this](const protocol::Frame& response) { onRegisterResponse(response); });
}

void ClientSession::onRegisterResponse(const protocol::Frame& response) {
    const std::uint32_t responseCode = *response.responseCode;
    if (responseCode == kConflict) {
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
    ClientEffectiveConfig registeredConfig = parseClientConfig(response);
    if (const auto configError = validateClientConfig(registeredConfig)) {
        events_.onError("REGISTER config invalid: " + *configError);
        breakConnection("invalid config", config_.reconnectDelay);
        return;
    }
    setConnectionState(ClientConnectionState::Registered);
    for (auto& [kind, slots] : stateSlots_) {
        std::erase_if(slots, [&](const auto& keyAndSlot) {
            return !keyAndSlot.first.empty() && std::ranges::none_of(registeredConfig.groups, [&](const auto& group) {
                return group.id == keyAndSlot.first;
            });
        });
    }
    applyServerConfig(std::move(registeredConfig));
    events_.onRtpTarget(rtpTarget);
    nextPingTime_ = SteadyClock::now() + std::chrono::milliseconds(serverConfig_.pingIntervalMs);
    resumeSlotsAfterRegister();
}

void ClientSession::sendPing() {
    protocol::Frame pingRequest;
    pingRequest.command = "PING";
    pingRequest.commandClass = 1;
    pingRequest.commandId = 2;
    pingRequest.args = {{"clientId", config_.clientId}};
    isPingInFlight_ = true;
    nextPingTime_ = SteadyClock::now() + std::chrono::milliseconds(serverConfig_.pingIntervalMs);
    sendRequest(std::move(pingRequest), [this](const protocol::Frame&) { isPingInFlight_ = false; });
}


void ClientSession::applyServerConfig(ClientEffectiveConfig config) {
    for (ClientGroupState& group : config.groups) {
        if (const auto pendingMute = getPendingValue(StateKind::Mute, group.id)) group.isMuted = *pendingMute;
        if (const auto pendingDeaf = getPendingValue(StateKind::Deaf, group.id)) group.isDeaf = *pendingDeaf;
    }
    serverConfig_ = std::move(config);
    hasReceivedConfig_ = true;
    events_.onConfig(serverConfig_);
}

void ClientSession::onServerRequest(const protocol::Frame& request) {
    if (request.version != protocol::kProtocolVersion) {
        protocol::Frame response = makeErrorFrame(request, protocol::code::kVersionNotSupported, "version 1 only");
        response.args.emplace_back("versions", std::to_string(protocol::kProtocolVersion));
        sendResponse(std::move(response));
        return;
    }
    const protocol::CommandInfo* commandInfo = protocol::findCommand(request.commandClass, request.commandId);
    if (commandInfo == nullptr || !commandInfo->isAcceptedFrom(protocol::Side::Server)) {
        sendResponse(makeErrorFrame(request, protocol::code::kUnknownCommand, "unknown command"));
        return;
    }
    const std::string& command = request.command;
    std::optional<protocol::Frame> errorResponse;
    if (command == "MUTE" || command == "UNMUTE") {
        applyServerStateCommand(request, StateKind::Mute, command == "MUTE");
    } else if (command == "DEAF" || command == "UNDEAF") {
        applyServerStateCommand(request, StateKind::Deaf, command == "DEAF");
    } else if (command == "CONF-CHG") {
        errorResponse = answerServerConfig(request);
    } else if (command == "SET-VOLUME" || command == "SET-GAIN") {
        errorResponse = answerServerSetting(request);
    } else if (command == "ALARM") {
        errorResponse = answerServerAlarm(request);
    } else if (command == "BYE") {
        sendResponse(protocol::makeResponse(request, protocol::code::kOk));
        closeAfterWrites();
        return;
    } else {
        errorResponse = makeErrorFrame(request, protocol::code::kUnknownCommand, "unknown command");
    }
    sendResponse(errorResponse ? std::move(*errorResponse) : protocol::makeResponse(request, protocol::code::kOk));
}

void ClientSession::applyServerStateCommand(const protocol::Frame& request, StateKind kind, bool value) {
    bool isChanged = false;
    if (const std::string* groupId = request.getArg("group")) {
        if (!getPendingValue(kind, *groupId)) isChanged = setLocalFlag(kind, *groupId, value);
    } else {
        for (const ClientGroupState& group : serverConfig_.groups) {
            if (!getPendingValue(kind, group.id)) isChanged = setLocalFlag(kind, group.id, value) || isChanged;
        }
    }
    if (isChanged) emitGroupState();
}

std::optional<protocol::Frame> ClientSession::answerServerConfig(const protocol::Frame& request) {
    ClientEffectiveConfig receivedConfig = parseClientConfig(request);
    if (const auto configError = validateClientConfig(receivedConfig)) {
        events_.onError("CONF-CHG config invalid: " + *configError);
        return makeErrorFrame(request, kInvalidArgument, *configError);
    }
    applyServerConfig(std::move(receivedConfig));
    return std::nullopt;
}

std::optional<protocol::Frame> ClientSession::answerServerSetting(const protocol::Frame& request) {
    const bool isVolume = request.command == "SET-VOLUME";
    const std::string argName = isVolume ? "volume" : "gain";
    const std::string* valueText = request.getArg(argName);
    const auto percent = valueText != nullptr ? parseUint(*valueText) : std::nullopt;
    if (!percent || *percent > kMaxPercent) return makeErrorFrame(request, kInvalidArgument, argName + " must be 0..200");
    std::optional<protocol::Frame> saveFailure;
    if (configFile_ != nullptr) {
        const auto saveError = isVolume ? configFile_->saveVolume(*percent) : configFile_->saveGain(*percent);
        if (saveError) {
            events_.onError("saving " + argName + ": " + *saveError);
            saveFailure = makeErrorFrame(request, kInternalError, "saving " + argName + ": " + *saveError);
        }
    }
    if (isVolume) {
        events_.onVolume(*percent);
    } else {
        events_.onGain(*percent);
    }
    return saveFailure;
}

std::optional<protocol::Frame> ClientSession::answerServerAlarm(const protocol::Frame& request) {
    const std::string* fromText = request.getArg("from");
    const std::string* durationText = request.getArg("duration");
    const auto durationSeconds = durationText != nullptr ? parseUint(*durationText) : std::nullopt;
    if (fromText == nullptr || !durationSeconds || *durationSeconds > kMaxAlarmSeconds) {
        return makeErrorFrame(request, kInvalidArgument, "from and duration 0..60 required");
    }
    events_.onAlarm(*fromText, *durationSeconds);
    return std::nullopt;
}

void ClientSession::setMute(std::optional<std::string> groupId, bool isMuted) {
    asio::post(ioContext_, [this, groupId = std::move(groupId), isMuted] {
        setStateCommand(StateKind::Mute, groupId, isMuted);
    });
}

void ClientSession::setDeaf(std::optional<std::string> groupId, bool isDeaf) {
    asio::post(ioContext_, [this, groupId = std::move(groupId), isDeaf] {
        setStateCommand(StateKind::Deaf, groupId, isDeaf);
    });
}

void ClientSession::setStateCommand(StateKind kind, std::optional<std::string> groupId, bool value) {
    auto& slots = stateSlots_[kind];
    const auto now = SteadyClock::now();
    bool isChanged = false;
    if (!groupId) {
        slots.clear();
        slots[""] = std::make_unique<StateSlot>(StateSlot{value, {}, now});
        for (const ClientGroupState& group : serverConfig_.groups) {
            isChanged = setLocalFlag(kind, group.id, value) || isChanged;
        }
    } else {
        // A pending all-groups command becomes one command per group; before the groups are known it stays whole.
        const auto allGroupsIterator = slots.find("");
        if (hasReceivedConfig_ && allGroupsIterator != slots.end()) {
            const bool allGroupsValue = allGroupsIterator->second->value;
            slots.erase(allGroupsIterator);
            for (const ClientGroupState& group : serverConfig_.groups) {
                slots[group.id] = std::make_unique<StateSlot>(StateSlot{allGroupsValue, {}, now});
            }
        }
        slots[*groupId] = std::make_unique<StateSlot>(StateSlot{value, {}, now});
        isChanged = setLocalFlag(kind, *groupId, value);
    }
    if (isChanged) emitGroupState();
    sendDueSlots();
}

void ClientSession::sendDueSlots() {
    const auto now = SteadyClock::now();
    for (StateKind kind : {StateKind::Mute, StateKind::Deaf}) {
        std::vector<std::string> dueSlotKeys;
        for (const auto& [slotKey, slot] : stateSlots_[kind]) {
            if (slot->nextAttemptTime <= now) dueSlotKeys.push_back(slotKey);
        }
        for (const std::string& slotKey : dueSlotKeys) {
            if (connectionState_ != ClientConnectionState::Registered) return;
            sendStateSlot(kind, slotKey);
        }
    }
    if (sendSlot_ && sendSlot_->nextAttemptTime <= now && connectionState_ == ClientConnectionState::Registered) {
        sendSendSlot();
    }
}

void ClientSession::sendStateSlot(StateKind kind, const std::string& slotKey) {
    StateSlot& slot = *stateSlots_[kind].at(slotKey);
    protocol::Frame request;
    if (kind == StateKind::Mute) {
        request = slot.value ? makeClientRequest("MUTE", 2, 5) : makeClientRequest("UNMUTE", 2, 6);
    } else {
        request = slot.value ? makeClientRequest("DEAF", 2, 7) : makeClientRequest("UNDEAF", 2, 8);
    }
    if (!slotKey.empty()) request.args.emplace_back("group", slotKey);
    slot.nextAttemptTime = SteadyClock::now() + config_.retryInterval;
    const std::uint32_t frameId = sendRequest(std::move(request), [this, kind](const protocol::Frame& response) {
        onStateResponse(kind, response.frameId, response);
    });
    if (frameId != 0) slot.attemptFrameIds.push_back(frameId);
}

void ClientSession::onStateResponse(StateKind kind, std::uint32_t frameId, const protocol::Frame& response) {
    const std::size_t resolvedSlotCount = std::erase_if(stateSlots_[kind], [this, frameId](const auto& keyAndSlot) {
        if (!hasFrameId(keyAndSlot.second->attemptFrameIds, frameId)) return false;
        forgetAttempts(keyAndSlot.second->attemptFrameIds);
        return true;
    });
    if (resolvedSlotCount == 0) return;
    if (*response.responseCode != protocol::code::kOk) events_.onError(describeRefusal(response));
    bool isChanged = false;
    for (const GroupFlag& groupFlag : parseGroupFlags(response, kind == StateKind::Mute ? "mute" : "deaf")) {
        if (!getPendingValue(kind, groupFlag.groupId)) {
            isChanged = setLocalFlag(kind, groupFlag.groupId, groupFlag.isSet) || isChanged;
        }
    }
    if (isChanged) emitGroupState();
}

std::optional<bool> ClientSession::getPendingValue(StateKind kind, const std::string& groupId) const {
    const auto kindIterator = stateSlots_.find(kind);
    if (kindIterator == stateSlots_.end()) return std::nullopt;
    const auto& slots = kindIterator->second;
    if (const auto slotIterator = slots.find(groupId); slotIterator != slots.end()) return slotIterator->second->value;
    if (const auto allGroupsIterator = slots.find(""); allGroupsIterator != slots.end()) {
        return allGroupsIterator->second->value;
    }
    return std::nullopt;
}

bool ClientSession::setLocalFlag(StateKind kind, const std::string& groupId, bool value) {
    for (ClientGroupState& group : serverConfig_.groups) {
        if (group.id != groupId) continue;
        bool& flag = kind == StateKind::Mute ? group.isMuted : group.isDeaf;
        if (flag == value) return false;
        flag = value;
        return true;
    }
    return false;
}

void ClientSession::emitGroupState() { events_.onGroupStateChanged(serverConfig_.groups); }

void ClientSession::startSendTo(SendToTarget target) {
    asio::post(ioContext_, [this, target = std::move(target)] {
        heldSendTo_ = target;
        isSendToConfirmed_ = false;
        setSendCommand(target);
    });
}

void ClientSession::stopSendTo() {
    asio::post(ioContext_, [this] {
        heldSendTo_.reset();
        isSendToConfirmed_ = false;
        setSendCommand(std::nullopt);
    });
}

void ClientSession::setSendCommand(std::optional<SendToTarget> target) {
    sendErrorCode_.reset();
    sendSlot_ = std::make_unique<SendSlot>(SendSlot{std::move(target), {}, SteadyClock::now()});
    emitSendStatus();
    sendDueSlots();
}

void ClientSession::sendSendSlot() {
    SendSlot& slot = *sendSlot_;
    protocol::Frame request = slot.target ? makeClientRequest("SEND-TO", 4, 1) : makeClientRequest("SEND-STOP", 4, 2);
    if (slot.target) {
        if (slot.target->clientId) request.args.emplace_back("client", *slot.target->clientId);
        if (slot.target->groupId) request.args.emplace_back("group", *slot.target->groupId);
        request.args.emplace_back("exclusive", slot.target->isExclusive ? "1" : "0");
    }
    slot.nextAttemptTime = SteadyClock::now() + config_.retryInterval;
    const std::uint32_t frameId = sendRequest(std::move(request), [this](const protocol::Frame& response) {
        onSendResponse(response.frameId, response);
    });
    if (frameId != 0) slot.attemptFrameIds.push_back(frameId);
}

void ClientSession::onSendResponse(std::uint32_t frameId, const protocol::Frame& response) {
    if (!sendSlot_ || !hasFrameId(sendSlot_->attemptFrameIds, frameId)) return;
    const bool wasSendTo = sendSlot_->target.has_value();
    forgetAttempts(sendSlot_->attemptFrameIds);
    sendSlot_.reset();
    const std::uint32_t responseCode = *response.responseCode;
    if (responseCode == protocol::code::kOk) {
        isSendToConfirmed_ = wasSendTo;
    } else {
        events_.onError(describeRefusal(response));
        if (wasSendTo) {
            heldSendTo_.reset();
            isSendToConfirmed_ = false;
            sendErrorCode_ = responseCode;
        }
    }
    emitSendStatus();
}

void ClientSession::resumeSlotsAfterRegister() {
    const auto now = SteadyClock::now();
    for (auto& [kind, slots] : stateSlots_) {
        for (auto& [slotKey, slot] : slots) {
            slot->attemptFrameIds.clear();
            slot->nextAttemptTime = now;
        }
    }
    if (sendSlot_) {
        sendSlot_->attemptFrameIds.clear();
        sendSlot_->nextAttemptTime = now;
    } else if (heldSendTo_) {
        // The server forgot the talk state with the old session.
        isSendToConfirmed_ = false;
        sendSlot_ = std::make_unique<SendSlot>(SendSlot{heldSendTo_, {}, now});
        emitSendStatus();
    }
    sendDueSlots();
}

void ClientSession::emitSendStatus() { events_.onSendToState({heldSendTo_, sendSlot_ != nullptr, sendErrorCode_}); }

void ClientSession::sendAlarm(std::string targetClientId, std::uint32_t durationSeconds) {
    asio::post(ioContext_, [this, targetClientId = std::move(targetClientId), durationSeconds] {
        sendAlarmNow(targetClientId, durationSeconds);
    });
}

void ClientSession::sendAlarmNow(const std::string& targetClientId, std::uint32_t durationSeconds) {
    if (connectionState_ != ClientConnectionState::Registered) {
        events_.onError("ALARM not sent: not connected");
        return;
    }
    protocol::Frame request = makeClientRequest("ALARM", 4, 3);
    request.args = {{"client", targetClientId}, {"duration", std::to_string(durationSeconds)}};
    sendRequest(std::move(request), [this](const protocol::Frame& response) {
        if (*response.responseCode != protocol::code::kOk) events_.onError(describeRefusal(response));
    });
}
