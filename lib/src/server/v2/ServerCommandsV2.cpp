#include "server/v2/ServerCommandsV2.hpp"

#include "config/ConfigCommon.hpp"
#include "config/ConfigReader.hpp"

#include <algorithm>
#include <charconv>
#include <iostream>

namespace v2 {

namespace {

constexpr std::uint32_t kClassSession = 1;
constexpr std::uint32_t kClassKeys = 2;
constexpr std::uint32_t kClassConfig = 3;
constexpr std::uint32_t kClassDevice = 4;
constexpr std::uint32_t kMaxAlarmSeconds = 60;

const char* getFlagText(bool isSet) {
    return isSet ? "1" : "0";
}

// A uint as the grammar writes it: no sign, no leading zeros.
std::optional<std::uint32_t> parseUint(const std::string* text) {
    if (text == nullptr || text->empty() || (text->size() > 1 && text->front() == '0')) return std::nullopt;
    std::uint32_t value = 0;
    auto [end, error] = std::from_chars(text->data(), text->data() + text->size(), value);
    if (error != std::errc{} || end != text->data() + text->size()) return std::nullopt;
    return value;
}

bool isLowercaseUuid(const std::string& text) {
    if (text.size() != 36) return false;
    for (std::size_t index = 0; index < text.size(); ++index) {
        bool isDashPlace = index == 8 || index == 13 || index == 18 || index == 23;
        char character = text[index];
        bool isHexDigit = (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
        if (isDashPlace ? character != '-' : !isHexDigit) return false;
    }
    return true;
}

bool isOneOf(const std::string* text, std::initializer_list<const char*> tokens) {
    return text != nullptr && std::ranges::any_of(tokens, [&](const char* token) { return *text == token; });
}

std::string joinNames(const std::vector<std::string>& names) {
    std::string joinedNames;
    for (const std::string& name : names) joinedNames += (joinedNames.empty() ? "" : ",") + name;
    return joinedNames;
}

protocol::Frame makeErrorResponse(const protocol::Frame& request, std::uint32_t responseCode, std::string message) {
    protocol::Frame response = protocol::makeResponse(request, responseCode);
    response.args.emplace_back("error", std::move(message));
    return response;
}

ServerCommandsV2Options fillDefaultOptions(ServerCommandsV2Options options) {
    if (!options.getNow) options.getNow = [] { return std::chrono::steady_clock::now(); };
    if (!options.getStateNow) options.getStateNow = [] { return std::chrono::system_clock::now(); };
    if (!options.writeLog) options.writeLog = [](const std::string& line) { std::cout << line << "\n"; };
    if (!options.post) options.post = [](std::function<void()> task) { task(); };
    return options;
}

// What a state command sets, by command id.
struct StateCommand {
    StateKind kind;
    bool value;
};

StateCommand getStateCommand(std::uint32_t commandId) {
    switch (commandId) {
    case 1: return {StateKind::Hear, true};
    case 2: return {StateKind::Hear, false};
    case 3: return {StateKind::Talk, true};
    case 4: return {StateKind::Talk, false};
    default: return {StateKind::Volume, false};
    }
}

} // namespace

ServerCommandsV2::ServerCommandsV2(ServerSettings& settings, KeyStateDb& keyStateDb, control::RequestSender& requestSender,
                                   ServerCommandsV2Options options)
    : settings_(settings), keyStateDb_(keyStateDb), requestSender_(requestSender), options_(fillDefaultOptions(std::move(options))) {}

std::optional<protocol::Frame> ServerCommandsV2::onRequest(const control::PeerRef& peer, const protocol::Frame& request) {
    if (request.commandClass == kClassSession && request.commandId == 1) return handleRegister(peer, request);
    if (request.commandClass == kClassConfig && request.commandId == 2) return handleReload(request);
    const protocol::CommandInfoV2* commandInfo = protocol::findCommandV2(request.commandClass, request.commandId);
    bool isAlarm = request.commandClass == kClassDevice && request.commandId == 3;
    bool isKeyEdit = request.commandClass == kClassConfig && (request.commandId == 3 || request.commandId == 4);
    bool isImplemented = request.commandClass == kClassSession || (request.commandClass == kClassKeys && request.commandId <= 5) || isKeyEdit || isAlarm;
    if (commandInfo == nullptr || !commandInfo->isSessionRequired || !isImplemented) {
        return makeErrorResponse(request, protocol::code::kUnknownCommand, "not implemented");
    }
    const std::string* clientId = request.getArg("clientId");
    const std::string* instance = request.getArg("instance");
    std::optional<control::PeerRef> previousPeer;
    if (clientId != nullptr && instance != nullptr) previousPeer = getSessionPeer({*clientId, *instance});
    const SessionV2* session = clientId != nullptr && instance != nullptr
                                   ? sessionTable_.touchSession({*clientId, *instance}, peer, request.frameId, options_.getNow())
                                   : nullptr;
    if (session == nullptr) return makeErrorResponse(request, protocol::code::kNoSession, "no session for this client and instance");
    if (previousPeer && *previousPeer != session->peer) {
        options_.writeLog("client " + (session->isKnown ? session->name : session->key.clientId) + ": moved " +
                          control::describePeer(*previousPeer) + " -> " + control::describePeer(session->peer));
        notifyRoutingChanged();
    }
    std::optional<protocol::Frame> response;
    if (request.commandClass == kClassSession && request.commandId == 3) {
        response = handleBye(*session, request);
    } else if (request.commandClass == kClassKeys) {
        response = handleStateCommand(*session, request);
    } else if (isKeyEdit) {
        response = handleKeyEdit(*session, request);
    } else if (isAlarm) {
        response = handleAlarm(*session, request);
    } else {
        response = protocol::makeResponse(request, protocol::code::kOk);
    }
    sendChangedTalkers();
    return response;
}

protocol::Frame ServerCommandsV2::handleRegister(const control::PeerRef& peer, const protocol::Frame& request) {
    const std::string* clientId = request.getArg("clientId");
    const std::string* instance = request.getArg("instance");
    const std::string* rtpPortText = request.getArg("rtpPort");
    std::optional<std::uint32_t> ssrc = parseUint(request.getArg("ssrc"));
    std::optional<std::uint32_t> rtpPort = parseUint(rtpPortText);
    bool isRtpPortValid = rtpPortText == nullptr || (rtpPort && *rtpPort >= 1 && *rtpPort <= 65535);
    bool isValid = clientId != nullptr && isLowercaseUuid(*clientId) && instance != nullptr && ssrc && isRtpPortValid &&
                   isOneOf(request.getArg("type"), {"desktop", "hardware", "web"}) && isOneOf(request.getArg("link"), {"ethernet", "wifi"}) &&
                   request.getArg("appVersion") != nullptr;
    if (!isValid) return makeErrorResponse(request, protocol::code::kInvalidArgument, "arg missing or invalid");
    const ClientEntry* client = settings_.findClientById(*clientId);
    SessionV2 session;
    session.key = {*clientId, *instance};
    session.name = client != nullptr ? client->name : "";
    session.isKnown = client != nullptr;
    session.ssrc = *ssrc;
    session.peer = peer;
    if (rtpPort) session.rtpPort = static_cast<std::uint16_t>(*rtpPort);
    session.link = *request.getArg("link");
    session.type = *request.getArg("type");
    session.highestFrameId = request.frameId;
    RegisterOutcome outcome = sessionTable_.registerSession(session, options_.getNow());
    if (outcome.isSsrcConflict) return makeErrorResponse(request, protocol::code::kConflict, "ssrc in use");
    for (const SessionV2& endedSession : outcome.endedSessions) {
        options_.writeLog("client " + endedSession.key.clientId + ": session replaced");
        endSession(endedSession);
    }
    requestSender_.acceptSessionInstance(session.key);
    if (!session.isKnown) {
        options_.writeLog("unknown client " + *clientId + " from " + control::describePeer(peer));
        if (auto error = keyStateDb_.recordUnknownClient(*clientId, session.link, session.type, options_.getStateNow())) {
            options_.writeLog("state: " + *error);
        }
    }
    protocol::Frame response = protocol::makeResponse(request, protocol::code::kOk);
    std::uint16_t serverRtpPort = options_.serverRtpPort != 0 ? options_.serverRtpPort : static_cast<std::uint16_t>(settings_.server.rtpPort);
    response.args = {{"serverRtpPort", std::to_string(serverRtpPort)}, {"versions", "2"}};
    for (auto& arg : getClientConfigArgs(session)) response.args.push_back(std::move(arg));
    std::string registeredClientId = *clientId;
    options_.post([this, registeredClientId] {
        sendChangedTalkers(registeredClientId);
        notifyRoutingChanged();
    });
    return response;
}

protocol::Frame ServerCommandsV2::handleReload(const protocol::Frame& request) {
    const std::string* clientId = request.getArg("clientId");
    const std::string* instance = request.getArg("instance");
    const SessionV2* session = clientId != nullptr && instance != nullptr ? sessionTable_.findSession({*clientId, *instance}) : nullptr;
    if (session != nullptr && !session->isKnown) return makeErrorResponse(request, protocol::code::kForbidden, "unknown client");
    std::optional<std::string> error = reloadSettings();
    if (options_.markConfigSeen) options_.markConfigSeen();
    if (error) return makeErrorResponse(request, protocol::code::kConfigInvalid, *error);
    return protocol::makeResponse(request, protocol::code::kOk);
}

std::optional<std::string> ServerCommandsV2::reloadSettings() {
    ServerLoadResult configLoadResult = ServerConfigFile::loadFile(options_.configPath);
    std::optional<std::string> error = configLoadResult.isOk() ? validate(*configLoadResult.settings) : configLoadResult.error;
    if (error) {
        options_.writeLog("config: reload failed: " + *error);
        return error;
    }
    applySettings(std::move(*configLoadResult.settings), getSessionKeys());
    return std::nullopt;
}

ServerCommandsV2::KeysByClientId ServerCommandsV2::getSessionKeys() const {
    KeysByClientId keysByClientId;
    for (const SessionV2& session : sessionTable_.getSessions()) {
        if (session.isKnown) keysByClientId[session.key.clientId] = keyStateDb_.getKeys(settings_, session.name);
    }
    return keysByClientId;
}

void ServerCommandsV2::keepRestartOnlyFields(ServerSettings& newSettings) const {
    const auto& writeLog = options_.writeLog;
    ServerBlock& newServer = newSettings.server;
    const ServerBlock& oldServer = settings_.server;
    keepRestartOnlyField("server.domainId", oldServer.domainId, newServer.domainId, writeLog);
    keepRestartOnlyField("server.bindAddress", oldServer.bindAddress, newServer.bindAddress, writeLog);
    keepRestartOnlyField("server.controlPort", oldServer.controlPort, newServer.controlPort, writeLog);
    keepRestartOnlyField("server.rtpPort", oldServer.rtpPort, newServer.rtpPort, writeLog);
    keepRestartOnlyField("server.dbPath", oldServer.dbPath, newServer.dbPath, writeLog);
    keepRestartOnlyField("server.sessionTimeoutS", oldServer.sessionTimeoutS, newServer.sessionTimeoutS, writeLog);
    keepRestartOnlyField("server.statsIntervalS", oldServer.statsIntervalS, newServer.statsIntervalS, writeLog);
    keepRestartOnlyField("server.rtPriorityOffset", oldServer.rtPriorityOffset, newServer.rtPriorityOffset, writeLog);
    keepRestartOnlyField("audio.sampleRate", settings_.audio.sampleRate, newSettings.audio.sampleRate, writeLog);
    keepRestartOnlyField("audio.framesPerChunk", settings_.audio.framesPerChunk, newSettings.audio.framesPerChunk, writeLog);
}

void ServerCommandsV2::applySettings(ServerSettings newSettings, const KeysByClientId& previousKeys) {
    keepRestartOnlyFields(newSettings);
    // Not a whole assignment: the mix thread reads audio and the startup copies of server fields.
    settings_.sourceName = std::move(newSettings.sourceName);
    settings_.configDir = std::move(newSettings.configDir);
    settings_.server.pingIntervalMs = newSettings.server.pingIntervalMs;
    settings_.server.dimDb = newSettings.server.dimDb;
    settings_.jitterProfiles = std::move(newSettings.jitterProfiles);
    settings_.dsp = std::move(newSettings.dsp);
    settings_.groups = std::move(newSettings.groups);
    settings_.clients = std::move(newSettings.clients);
    settings_.lines = std::move(newSettings.lines);
    if (auto error = keyStateDb_.cleanUp(settings_)) options_.writeLog("state: " + *error);
    for (const SessionV2& session : sessionTable_.getSessions()) {
        const ClientEntry* client = settings_.findClientById(session.key.clientId);
        sessionTable_.setClientName(session.key.clientId, client != nullptr ? client->name : "");
        if (client == nullptr && session.isKnown) {
            if (auto error = keyStateDb_.recordUnknownClient(session.key.clientId, session.link, session.type, options_.getStateNow())) {
                options_.writeLog("state: " + *error);
            }
        }
    }
    KeysByClientId nextKeys = getSessionKeys();
    const auto getClientKeys = [](const KeysByClientId& keysByClientId, const std::string& clientId) {
        auto keysIt = keysByClientId.find(clientId);
        return keysIt == keysByClientId.end() ? std::vector<ClientKey>{} : keysIt->second;
    };
    for (const SessionV2& session : sessionTable_.getSessions()) {
        const std::string& clientId = session.key.clientId;
        if (getClientKeys(previousKeys, clientId) != getClientKeys(nextKeys, clientId)) sessionTable_.increaseKeysRev(clientId);
    }
    for (const SessionV2& session : sessionTable_.getSessions()) sendConfChg(session);
    options_.writeLog("config: reloaded " + settings_.sourceName);
    sendChangedTalkers();
    notifyRoutingChanged();
}

void ServerCommandsV2::sendConfChg(const SessionV2& session) {
    protocol::Frame request;
    request.command = "CONF-CHG";
    request.commandClass = kClassConfig;
    request.commandId = 1;
    request.args = getClientConfigArgs(session);
    requestSender_.sendRequest(session.key, std::move(request), protocol::Delivery::Latest,
                               [this, clientId = session.key.clientId](std::optional<protocol::Frame> response) {
                                   if (!response || response->responseCode == protocol::code::kOk) return;
                                   options_.writeLog("client " + clientId + " refused CONF-CHG: " +
                                                     std::to_string(response->responseCode.value_or(0)));
                               });
}

protocol::Frame ServerCommandsV2::handleKeyEdit(const SessionV2& session, const protocol::Frame& request) {
    if (!session.isKnown) return makeErrorResponse(request, protocol::code::kForbidden, "unknown client");
    const std::string clientId = session.key.clientId;
    const std::string clientName = session.name;
    const auto answer = [&](std::uint32_t responseCode, std::string message) {
        return makeKeyStateResponse(request, clientId, responseCode, std::move(message));
    };
    bool isAdd = request.commandId == 3;
    const std::string* target = request.getArg("target");
    const std::string* positionText = request.getArg("position");
    std::optional<std::uint32_t> position = parseUint(positionText);
    if (target == nullptr) return answer(protocol::code::kInvalidArgument, "target missing");
    if (isAdd && !settings_.findTargetKind(*target)) return answer(protocol::code::kNotFound, "unknown target");
    if (isAdd && *target == clientName) return answer(protocol::code::kInvalidArgument, "target is the sender");
    if (isAdd && positionText != nullptr && !position) return answer(protocol::code::kInvalidArgument, "position invalid");
    KeysByClientId previousKeys = getSessionKeys();
    KeyEditResult editResult;
    if (isAdd) {
        std::optional<std::size_t> keyPosition = position ? std::optional<std::size_t>(*position) : std::nullopt;
        editResult = addConfigKey(options_.configPath, clientName, *target, keyPosition, options_.saveConfigDocument);
    } else {
        KeyRemoval removal = removeConfigKeyKeepingState(keyStateDb_, options_.configPath, clientName, *target, options_.saveConfigDocument);
        if (removal.stateError) options_.writeLog("state: " + removal.stateError->message);
        if (removal.isConfigReverted) {
            if (options_.markConfigSeen) options_.markConfigSeen();
            return answer(protocol::code::kInternalError, removal.stateError->message + "; nothing changed");
        }
        if (removal.revertError) {
            options_.writeLog("config: CONFIG REVERT FAILED, " + options_.configPath + " lacks key \"" + *target + "\" of " + clientName +
                              " but the state still has it: " + *removal.revertError);
            return answer(protocol::code::kInternalError, removal.stateError->message + "; config revert failed: " + *removal.revertError);
        }
        editResult = std::move(removal.configEdit);
    }
    if (editResult.isOk()) {
        if (!editResult.error.empty()) options_.writeLog("config: " + editResult.error);
        if (options_.markConfigSeen) options_.markConfigSeen();
        applySettings(std::move(*editResult.settings), previousKeys);
        return answer(protocol::code::kOk, "");
    }
    switch (editResult.status) {
    case KeyEditResult::Status::NotFound: return answer(protocol::code::kNotFound, editResult.error);
    case KeyEditResult::Status::Conflict: return answer(protocol::code::kConflict, editResult.error);
    case KeyEditResult::Status::InvalidArgument: return answer(protocol::code::kInvalidArgument, editResult.error);
    case KeyEditResult::Status::InvalidConfig: return answer(protocol::code::kConfigInvalid, editResult.error);
    default:
        options_.writeLog("config: " + editResult.error);
        return answer(protocol::code::kInternalError, editResult.error);
    }
}

protocol::Frame ServerCommandsV2::handleAlarm(const SessionV2& session, const protocol::Frame& request) {
    if (!session.isKnown) return makeErrorResponse(request, protocol::code::kForbidden, "unknown client");
    const std::string* target = request.getArg("target");
    if (target == nullptr) return makeErrorResponse(request, protocol::code::kInvalidArgument, "target missing");
    std::optional<TargetKind> targetKind = settings_.findTargetKind(*target);
    if (!targetKind) return makeErrorResponse(request, protocol::code::kNotFound, "unknown target");
    if (*targetKind == TargetKind::Group) return makeErrorResponse(request, protocol::code::kInvalidArgument, "target is a group");
    std::optional<std::uint32_t> duration = parseUint(request.getArg("duration"));
    if (!duration || *duration > kMaxAlarmSeconds) return makeErrorResponse(request, protocol::code::kInvalidArgument, "duration out of range");
    const SessionV2* targetSession = sessionTable_.findSessionByName(*target);
    if (targetSession == nullptr) return makeErrorResponse(request, protocol::code::kTargetOffline, "target not connected");
    protocol::Frame alarm;
    alarm.command = "ALARM";
    alarm.commandClass = kClassDevice;
    alarm.commandId = 3;
    alarm.args = {{"from", session.name}, {"duration", std::to_string(*duration)}};
    requestSender_.sendRequest(targetSession->key, std::move(alarm), protocol::Delivery::Resend, [](std::optional<protocol::Frame>) {});
    return protocol::makeResponse(request, protocol::code::kOk);
}

protocol::Frame ServerCommandsV2::makeKeyStateResponse(const protocol::Frame& request, const std::string& clientId,
                                                       std::uint32_t responseCode, std::string message) const {
    protocol::Frame response = protocol::makeResponse(request, responseCode);
    if (responseCode != protocol::code::kOk) response.args.emplace_back("error", std::move(message));
    for (auto& arg : getKeyStateArgs(clientId)) response.args.push_back(std::move(arg));
    return response;
}

bool ServerCommandsV2::sendSetVolume(const std::string& clientName, std::uint32_t volumePercent) {
    return sendDeviceCommand(clientName, "SET-VOLUME", 1, "volume", volumePercent);
}

bool ServerCommandsV2::sendSetGain(const std::string& clientName, std::uint32_t gainPercent) {
    return sendDeviceCommand(clientName, "SET-GAIN", 2, "gain", gainPercent);
}

bool ServerCommandsV2::sendDeviceCommand(const std::string& clientName, const char* command, std::uint32_t commandId,
                                         const char* argName, std::uint32_t percent) {
    const SessionV2* session = sessionTable_.findSessionByName(clientName);
    if (session == nullptr) return false;
    protocol::Frame request;
    request.command = command;
    request.commandClass = kClassDevice;
    request.commandId = commandId;
    request.args = {{argName, std::to_string(percent)}};
    requestSender_.sendRequest(session->key, std::move(request), protocol::Delivery::Resend,
                               [this, clientName, command = std::string(command)](std::optional<protocol::Frame> response) {
                                   if (!response || response->responseCode == protocol::code::kOk) return;
                                   options_.writeLog("client " + clientName + " refused " + command + ": " +
                                                     std::to_string(response->responseCode.value_or(0)));
                               });
    return true;
}

std::optional<KeyStateError> ServerCommandsV2::setAdminHear(const std::string& clientName, const std::string& target, bool isHearing) {
    return applyAdminChange(clientName, StateKind::Hear, target, isHearing ? 1 : 2, {},
                            [&] { return keyStateDb_.setHear(settings_, clientName, target, isHearing); });
}

std::optional<KeyStateError> ServerCommandsV2::setAdminTalk(const std::string& clientName, const std::string& target, bool isTalking) {
    return applyAdminChange(clientName, StateKind::Talk, target, isTalking ? 3 : 4, {},
                            [&] { return keyStateDb_.setTalk(settings_, clientName, target, isTalking); });
}

std::optional<KeyStateError> ServerCommandsV2::stopAdminTalkAll(const std::string& clientName) {
    return applyAdminChange(clientName, StateKind::Talk, "", 4, {}, [&] { return keyStateDb_.stopAllTalk(settings_, clientName); });
}

std::optional<KeyStateError> ServerCommandsV2::setAdminListenVolume(const std::string& clientName, const std::string& target,
                                                                    int volumePercent) {
    return applyAdminChange(clientName, StateKind::Volume, target, 5, {{"volume", std::to_string(volumePercent)}},
                            [&] { return keyStateDb_.setVolume(settings_, clientName, target, volumePercent); });
}

std::optional<KeyStateError> ServerCommandsV2::applyAdminChange(const std::string& clientName, StateKind kind, const std::string& target,
                                                                std::uint32_t commandId, const Args& extraArgs,
                                                                const KeyStateChange& change) {
    const ClientEntry* client = settings_.findClient(clientName);
    if (client == nullptr) return KeyStateError{KeyStateError::Kind::NotFound, "unknown client"};
    if (!target.empty() && !settings_.findTargetKind(target)) return KeyStateError{KeyStateError::Kind::NotFound, "unknown target"};
    if (target == clientName) return KeyStateError{KeyStateError::Kind::InvalidArgument, "target is the client"};
    const std::string clientId = client->id;
    std::vector<ClientKey> previousKeys = keyStateDb_.getKeys(settings_, clientName);
    std::optional<KeyStateError> stateError = change();
    if (stateError && stateError->kind == KeyStateError::Kind::WriteFailed) options_.writeLog("state: " + stateError->message);
    bool isChanged = keyStateDb_.getKeys(settings_, clientName) != previousKeys;
    if (isChanged) {
        sessionTable_.increaseKeysRev(clientId);
        sendChangedTalkers();
        notifyRoutingChanged();
    }
    if (stateError && !isChanged) return stateError;
    const SessionV2* session = sessionTable_.findSessionByClientId(clientId);
    if (session == nullptr) return stateError;
    if (kind == StateKind::Talk && target.empty()) {
        std::vector<AdminSlotKey> talkSlotKeys;
        for (const auto& [slotKey, slot] : adminSlots_) {
            if (std::get<0>(slotKey) == clientId && std::get<1>(slotKey) == StateKind::Talk) talkSlotKeys.push_back(slotKey);
        }
        for (const AdminSlotKey& slotKey : talkSlotKeys) dropAdminSlot(slotKey);
    }
    AdminSlotKey slotKey{clientId, kind, target};
    dropAdminSlot(slotKey);
    const protocol::CommandInfoV2* commandInfo = protocol::findCommandV2(kClassKeys, commandId);
    protocol::Frame request;
    request.command = std::string(commandInfo->command);
    request.commandClass = kClassKeys;
    request.commandId = commandId;
    if (!target.empty()) request.args.emplace_back("target", target);
    for (const auto& arg : extraArgs) request.args.push_back(arg);
    bool isTalkAllPending = adminSlots_.contains({clientId, StateKind::Talk, ""});
    if (kind == StateKind::Talk && !target.empty() && isTalkAllPending) {
        adminSlots_[slotKey] = {0, nextSlotSerial_++, std::move(request)};
        return stateError;
    }
    sendAdminRequest(session->key, slotKey, std::move(request));
    return stateError;
}

void ServerCommandsV2::sendAdminRequest(const control::SessionKey& session, const AdminSlotKey& slotKey, protocol::Frame request) {
    for (auto& arg : getKeyStateArgs(session.clientId)) request.args.push_back(std::move(arg));
    std::uint64_t slotSerial = nextSlotSerial_++;
    control::RequestHandle requestHandle = requestSender_.sendRequest(
        session, std::move(request), protocol::Delivery::State, [this, slotKey, slotSerial](std::optional<protocol::Frame> response) {
            auto slotIt = adminSlots_.find(slotKey);
            if (slotIt == adminSlots_.end() || slotIt->second.slotSerial != slotSerial) return;
            adminSlots_.erase(slotIt);
            if (response && std::get<2>(slotKey).empty()) sendHeldTalkSlots(std::get<0>(slotKey));
        });
    adminSlots_[slotKey] = {requestHandle, slotSerial, std::nullopt};
}

void ServerCommandsV2::sendHeldTalkSlots(const std::string& clientId) {
    std::vector<std::pair<AdminSlotKey, protocol::Frame>> heldRequests;
    for (auto slotIt = adminSlots_.begin(); slotIt != adminSlots_.end();) {
        if (std::get<0>(slotIt->first) == clientId && slotIt->second.heldRequest) {
            heldRequests.emplace_back(slotIt->first, std::move(*slotIt->second.heldRequest));
            slotIt = adminSlots_.erase(slotIt);
        } else {
            ++slotIt;
        }
    }
    const SessionV2* session = sessionTable_.findSessionByClientId(clientId);
    if (session == nullptr) return;
    for (auto& [slotKey, request] : heldRequests) sendAdminRequest(session->key, slotKey, std::move(request));
}

void ServerCommandsV2::dropAdminSlot(const AdminSlotKey& slotKey) {
    auto slotIt = adminSlots_.find(slotKey);
    if (slotIt == adminSlots_.end()) return;
    if (!slotIt->second.heldRequest) requestSender_.cancelRequest(slotIt->second.requestHandle);
    adminSlots_.erase(slotIt);
}

void ServerCommandsV2::dropClientAdminSlots(const std::string& clientId) {
    std::erase_if(adminSlots_, [&](const auto& slotEntry) { return std::get<0>(slotEntry.first) == clientId; });
}

protocol::Frame ServerCommandsV2::handleBye(const SessionV2& session, const protocol::Frame& request) {
    std::optional<SessionV2> removedSession = sessionTable_.removeSession(session.key);
    if (removedSession) endSession(*removedSession);
    return protocol::makeResponse(request, protocol::code::kOk);
}

protocol::Frame ServerCommandsV2::handleStateCommand(const SessionV2& session, const protocol::Frame& request) {
    if (!session.isKnown) return makeErrorResponse(request, protocol::code::kForbidden, "unknown client");
    const std::string clientId = session.key.clientId;
    const std::string clientName = session.name;
    const auto answer = [&](std::uint32_t responseCode, std::string message) {
        return makeKeyStateResponse(request, clientId, responseCode, std::move(message));
    };
    StateCommand stateCommand = getStateCommand(request.commandId);
    const std::string* target = request.getArg("target");
    bool isTalkStopAll = stateCommand.kind == StateKind::Talk && !stateCommand.value && target == nullptr;
    if (target == nullptr && !isTalkStopAll) return answer(protocol::code::kInvalidArgument, "target missing");
    if (target != nullptr && !settings_.findTargetKind(*target)) return answer(protocol::code::kNotFound, "unknown target");
    if (target != nullptr && *target == clientName) return answer(protocol::code::kInvalidArgument, "target is the sender");
    std::optional<std::uint32_t> volume = parseUint(request.getArg("volume"));
    if (stateCommand.kind == StateKind::Volume && (!volume || *volume > 200)) {
        return answer(protocol::code::kInvalidArgument, "volume out of range");
    }
    std::vector<ClientKey> previousKeys = keyStateDb_.getKeys(settings_, clientName);
    std::optional<KeyStateError> stateError;
    if (isTalkStopAll) {
        for (const ClientKey& key : previousKeys) {
            if (!key.talk || !sessionTable_.isFrameIdCurrent(clientId, StateKind::Talk, key.target, request.frameId)) continue;
            if (!stateError) stateError = keyStateDb_.setTalk(settings_, clientName, key.target, false);
            if (!stateError) dropAdminSlot({clientId, StateKind::Talk, key.target});
        }
        if (sessionTable_.isFrameIdCurrent(clientId, StateKind::Talk, "", request.frameId)) {
            sessionTable_.storeTalkAllFrameId(clientId, request.frameId);
            bool isTalkAllPending = adminSlots_.contains({clientId, StateKind::Talk, ""});
            dropAdminSlot({clientId, StateKind::Talk, ""});
            if (isTalkAllPending) sendHeldTalkSlots(clientId);
        }
    } else if (sessionTable_.isFrameIdCurrent(clientId, stateCommand.kind, *target, request.frameId)) {
        if (stateCommand.kind == StateKind::Hear) stateError = keyStateDb_.setHear(settings_, clientName, *target, stateCommand.value);
        if (stateCommand.kind == StateKind::Talk) stateError = keyStateDb_.setTalk(settings_, clientName, *target, stateCommand.value);
        if (stateCommand.kind == StateKind::Volume) {
            stateError = keyStateDb_.setVolume(settings_, clientName, *target, static_cast<int>(*volume));
        }
        if (!stateError) {
            sessionTable_.storeFrameId(clientId, stateCommand.kind, *target, request.frameId);
            dropAdminSlot({clientId, stateCommand.kind, *target});
        }
    }
    if (keyStateDb_.getKeys(settings_, clientName) != previousKeys) {
        sessionTable_.increaseKeysRev(clientId);
        notifyRoutingChanged();
    }
    if (stateError && stateError->kind == KeyStateError::Kind::NotFound) return answer(protocol::code::kNotFound, "not a key");
    if (stateError && stateError->kind == KeyStateError::Kind::WriteFailed) {
        options_.writeLog("state: " + stateError->message);
        return answer(protocol::code::kInternalError, "state write failed");
    }
    if (stateError) return answer(protocol::code::kInvalidArgument, stateError->message);
    return answer(protocol::code::kOk, "");
}

std::optional<control::PeerRef> ServerCommandsV2::getSessionPeer(const control::SessionKey& session) const {
    const SessionV2* liveSession = sessionTable_.findSession(session);
    return liveSession == nullptr ? std::nullopt : std::optional<control::PeerRef>(liveSession->peer);
}

void ServerCommandsV2::onFrameIdsWrapped() {
    for (const SessionV2& session : sessionTable_.removeAll()) endSession(session);
}

void ServerCommandsV2::onTick() {
    std::chrono::milliseconds sessionTimeout = std::chrono::seconds(settings_.server.sessionTimeoutS);
    for (const SessionV2& session : sessionTable_.removeExpired(options_.getNow(), sessionTimeout, options_.getLastRtpTime)) {
        options_.writeLog("client " + session.key.clientId + ": session timed out");
        endSession(session);
    }
    sendChangedTalkers();
    notifyRoutingChanged();
}

void ServerCommandsV2::endSession(const SessionV2& session) {
    requestSender_.dropSessionRequests(session.key);
    dropClientAdminSlots(session.key.clientId);
    sentTalkersByClientId_.erase(session.key.clientId);
    notifyRoutingChanged();
}

ServerCommandsV2::Args ServerCommandsV2::getKeyStateArgs(const std::string& clientId) const {
    const SessionV2* session = sessionTable_.findSessionByClientId(clientId);
    std::vector<ClientKey> keys = session != nullptr && session->isKnown ? keyStateDb_.getKeys(settings_, session->name) : std::vector<ClientKey>{};
    Args args{{"keysRev", std::to_string(sessionTable_.getKeysRev(clientId))}, {"keys", std::to_string(keys.size())}};
    for (std::size_t index = 0; index < keys.size(); ++index) {
        const ClientKey& key = keys[index];
        std::string prefix = "keys." + std::to_string(index + 1) + ".";
        args.emplace_back(prefix + "target", key.target);
        args.emplace_back(prefix + "type", key.kind == TargetKind::Group ? "group" : "client");
        args.emplace_back(prefix + "hear", getFlagText(key.hear));
        args.emplace_back(prefix + "talk", getFlagText(key.talk));
        args.emplace_back(prefix + "volume", std::to_string(key.volume));
        args.emplace_back(prefix + "adhoc", getFlagText(key.isAdhoc));
        args.emplace_back(prefix + "autoJoin", getFlagText(key.autoJoin));
        args.emplace_back(prefix + "autoTalk", getFlagText(key.autoTalk));
    }
    return args;
}

ServerCommandsV2::Args ServerCommandsV2::getClientConfigArgs(const SessionV2& session) const {
    EffectiveClientConfig clientConfig = resolveClientConfig(settings_, session.key.clientId, session.link);
    Args args{
        {"known", getFlagText(clientConfig.isKnown)},
        {"name", clientConfig.name},
        {"audio.sampleRate", std::to_string(clientConfig.audio.sampleRate)},
        {"audio.framesPerChunk", std::to_string(clientConfig.audio.framesPerChunk)},
        {"ping.intervalMs", std::to_string(clientConfig.pingIntervalMs)},
    };
    for (auto& [fieldName, fieldText] : getJitterFieldTexts(clientConfig.jitter)) args.emplace_back("jitter." + fieldName, std::move(fieldText));
    for (auto& arg : getKeyStateArgs(session.key.clientId)) args.push_back(std::move(arg));
    args.emplace_back("groups", joinNames(clientConfig.groups));
    args.emplace_back("clients", joinNames(clientConfig.clients));
    return args;
}

RoutingV2 ServerCommandsV2::buildRouting() const {
    std::vector<RoutingClientV2> routingClients;
    control::SteadyTime now = options_.getNow();
    for (const SessionV2& session : sessionTable_.getSessions()) {
        if (!session.isKnown) continue;
        routingClients.push_back({session.key.clientId, session.name, sessionTable_.isOnline(session, now, options_.onlineWindow, options_.getLastRtpTime),
                                  keyStateDb_.getKeys(settings_, session.name)});
    }
    return RoutingV2(routingClients, settings_.server.dimDb);
}

void ServerCommandsV2::sendChangedTalkers(const std::string& forcedClientId) {
    RoutingV2 routing = buildRouting();
    for (const SessionV2& session : sessionTable_.getSessions()) {
        std::vector<TalkerRecord> talkers = session.isKnown ? routing.getTalkers(session.name) : std::vector<TalkerRecord>{};
        auto sentIt = sentTalkersByClientId_.find(session.key.clientId);
        bool isChanged = sentIt == sentTalkersByClientId_.end() || sentIt->second != talkers;
        if (!isChanged && session.key.clientId != forcedClientId) continue;
        protocol::Frame request;
        request.command = "TALKERS";
        request.commandClass = kClassKeys;
        request.commandId = 6;
        request.args.emplace_back("talkers", std::to_string(talkers.size()));
        for (std::size_t index = 0; index < talkers.size(); ++index) {
            std::string prefix = "talkers." + std::to_string(index + 1) + ".";
            request.args.emplace_back(prefix + "name", talkers[index].name);
            request.args.emplace_back(prefix + "via", talkers[index].isDirect ? "direct" : "group");
            if (!talkers[index].isDirect) request.args.emplace_back(prefix + "group", talkers[index].group);
        }
        requestSender_.sendRequest(session.key, std::move(request), protocol::Delivery::Latest, [](std::optional<protocol::Frame>) {});
        sentTalkersByClientId_[session.key.clientId] = std::move(talkers);
    }
}

void ServerCommandsV2::notifyRoutingChanged() {
    if (onRoutingChanged_) onRoutingChanged_();
}

} // namespace v2
