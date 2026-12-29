// Client protocol core against a scripted fake server on loopback TCP.

#include "check.hpp"
#include "client/ClientEffectiveConfig.hpp"
#include "client/ClientSession.hpp"
#include "config/ClientConfigFile.hpp"
#include "control/ControlServer.hpp"
#include "control/ServerProtocol.hpp"
#include "control/SessionRegistry.hpp"
#include "fake_graph.hpp"
#include "fake_raptor_server.hpp"
#include "server/ServerCommands.hpp"
#include "server/ServerControlHandler.hpp"
#include "server/ServerCore.hpp"

#include <asio.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <memory>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

const std::string kAnna = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kBen = "a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01";

const std::string kRegisterResponseLine =
    "RAPTOR:1:1|0~REGISTER-1-1-18~serverRtpPort:5004~versions:1~known:1~name:Anna~audio.sampleRate:48000~"
    "audio.framesPerChunk:96~ping.intervalMs:40~jitter.depthLevelsChunks:3,6~jitter.storeChunks:128~"
    "groups:stage,foh~groups.stage.name:Stage\\c left~groups.stage.mute:0~groups.stage.deaf:1~"
    "groups.stage.volume:90~groups.foh.name:FOH~groups.foh.mute:1~clients:" +
    kBen + "~clients." + kBen + ".name:Ben";

// Records every event.
struct RecordingEvents : ClientSessionEvents {
    std::vector<ClientConnectionState> connectionStates;
    std::vector<ClientEffectiveConfig> configs;
    std::vector<ClientGroupState> latestGroups;
    std::vector<std::pair<std::string, std::uint32_t>> alarms;
    std::vector<std::uint32_t> volumes;
    std::vector<std::uint32_t> gains;
    std::vector<SendToStatus> sendStatuses;
    std::vector<RtpTarget> rtpTargets;
    std::vector<std::string> errors;

    void onConnectionState(ClientConnectionState state) override { connectionStates.push_back(state); }
    void onConfig(const ClientEffectiveConfig& config) override {
        configs.push_back(config);
        latestGroups = config.groups;
    }
    void onGroupStateChanged(const std::vector<ClientGroupState>& groups) override { latestGroups = groups; }
    void onAlarm(const std::string& fromClientId, std::uint32_t durationSeconds) override {
        alarms.emplace_back(fromClientId, durationSeconds);
    }
    void onVolume(std::uint32_t volumePercent) override { volumes.push_back(volumePercent); }
    void onGain(std::uint32_t gainPercent) override { gains.push_back(gainPercent); }
    void onSendToState(const SendToStatus& status) override { sendStatuses.push_back(status); }
    void onRtpTarget(const RtpTarget& target) override { rtpTargets.push_back(target); }
    void onError(const std::string& message) override { errors.push_back(message); }

    const ClientGroupState& getGroup(const std::string& groupId) const {
        for (const auto& group : latestGroups) {
            if (group.id == groupId) return group;
        }
        CHECK(false);
        return latestGroups.front();
    }
    bool isRegistered() const {
        return !connectionStates.empty() && connectionStates.back() == ClientConnectionState::Registered;
    }
    std::size_t getRegisteredCount() const {
        std::size_t registeredCount = 0;
        for (ClientConnectionState state : connectionStates) {
            registeredCount += state == ClientConnectionState::Registered ? 1 : 0;
        }
        return registeredCount;
    }
};

ClientSessionConfig makeSessionConfig(const FakeRaptorServer& server) {
    ClientSessionConfig config;
    config.clientId = kAnna;
    config.link = "wifi";
    config.serverHost = "127.0.0.1";
    config.serverPort = server.port;
    config.retryInterval = 50ms;
    config.requestTimeout = 300ms;
    config.reconnectDelay = 50ms;
    config.versionRetryDelay = 400ms;
    config.tickInterval = 5ms;
    return config;
}

bool isLowerHex(const std::string& text) {
    return text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::uint32_t getFrameUint(const protocol::Frame& frame, const std::string& key) {
    const std::string* valueText = frame.getArg(key);
    CHECK(valueText != nullptr);
    return *parseUint(*valueText);
}

void testParseClientConfig() {
    const protocol::DecodeResult decoded = protocol::decode(kRegisterResponseLine);
    CHECK(decoded.isOk());
    const ClientEffectiveConfig config = parseClientConfig(*decoded.frame);
    CHECK(config.isKnown);
    CHECK(config.name == "Anna");
    CHECK(config.audio.sampleRate == 48000);
    CHECK(config.audio.framesPerChunk == 96);
    CHECK(config.pingIntervalMs == 40);
    CHECK((config.jitter.depthLevelsChunks == std::vector<std::uint32_t>{3, 6}));
    CHECK(config.jitter.storeChunks == 128);
    CHECK(config.jitter.inboxChunks == JitterConfig{}.inboxChunks);
    CHECK(config.groups.size() == 2);
    CHECK((config.groups[0] == ClientGroupState{"stage", "Stage: left", false, true, 90}));
    CHECK((config.groups[1] == ClientGroupState{"foh", "FOH", true, false, 100}));
    CHECK((config.clients == std::vector<ClientPeer>{{kBen, "Ben"}}));
}

void testRegisterAndConfig() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    ClientSessionConfig sessionConfig = makeSessionConfig(server);
    sessionConfig.serverHost = "localhost";
    ClientSession session(ioContext, sessionConfig, events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }));

    const auto registers = server.getRequests("REGISTER");
    CHECK(registers.size() == 1);
    const protocol::Frame& registerRequest = registers[0];
    CHECK(*registerRequest.getArg("type") == "desktop");
    CHECK(*registerRequest.getArg("clientId") == kAnna);
    CHECK(*registerRequest.getArg("link") == "wifi");
    CHECK(*registerRequest.getArg("appVersion") == "2.0.0");
    CHECK(registerRequest.getArg("rtpPort") == nullptr);
    const std::string instance = *registerRequest.getArg("instance");
    CHECK(instance.size() == 16 && isLowerHex(instance));
    CHECK(instance == session.getInstance());
    const std::uint32_t ssrc = getFrameUint(registerRequest, "ssrc");
    CHECK(ssrc != 0);

    CHECK(events.configs.size() == 1);
    CHECK(events.configs[0].isKnown);
    CHECK(events.configs[0].groups.size() == 2);
    CHECK(events.getGroup("foh").isMuted);
    CHECK(events.rtpTargets.size() == 1);
    CHECK(events.rtpTargets[0].serverIp == "127.0.0.1");
    CHECK(events.rtpTargets[0].localIp == "127.0.0.1");
    CHECK(events.rtpTargets[0].serverRtpPort == 5004);
    CHECK(events.rtpTargets[0].ssrc == ssrc);
}

void testFixedRtpPortIsSent() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    ClientSessionConfig sessionConfig = makeSessionConfig(server);
    sessionConfig.fixedRtpPort = 40000;
    ClientSession session(ioContext, sessionConfig, events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }));
    CHECK(*server.getRequests("REGISTER")[0].getArg("rtpPort") == "40000");
}

// Every request frame id the server saw, in order.
std::vector<std::uint32_t> getRequestFrameIds(const FakeRaptorServer& server) {
    std::vector<std::uint32_t> frameIds;
    for (const auto& request : server.receivedRequests) frameIds.push_back(request.frameId);
    return frameIds;
}

bool isStrictlyIncreasing(const std::vector<std::uint32_t>& frameIds) {
    for (std::size_t index = 1; index < frameIds.size(); ++index) {
        if (frameIds[index] <= frameIds[index - 1]) return false;
    }
    return true;
}

void testPingsAtConfiguredInterval() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    ClientSession session(ioContext, makeSessionConfig(server), events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }));
    runFor(ioContext, 200ms);
    const auto pings = server.getRequests("PING");
    CHECK(pings.size() >= 4 && pings.size() <= 8);
    CHECK(*pings[0].getArg("clientId") == kAnna);
    CHECK(isStrictlyIncreasing(getRequestFrameIds(server)));
}

void testServerRestartReregisters() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    ClientSession session(ioContext, makeSessionConfig(server), events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return server.getRequests("PING").size() >= 2; }));
    server.stop();
    runFor(ioContext, 150ms);
    CHECK(!events.isRegistered());
    server.restart();
    CHECK(runUntil(ioContext, [&] { return events.getRegisteredCount() == 2; }));
    CHECK(runUntil(ioContext, [&] { return server.getRequests("PING").size() >= 4; }));

    const auto registers = server.getRequests("REGISTER");
    CHECK(registers.size() == 2);
    CHECK(*registers[0].getArg("instance") == *registers[1].getArg("instance"));
    CHECK(*registers[0].getArg("ssrc") != *registers[1].getArg("ssrc"));
    CHECK(isStrictlyIncreasing(getRequestFrameIds(server)));
    CHECK(events.rtpTargets.size() == 2);
}

void testNoSessionReregisters() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    bool isSessionLost = false;
    server.answer = [&](const protocol::Frame& request) -> std::optional<protocol::Frame> {
        if (request.command == "PING" && !isSessionLost) {
            isSessionLost = true;
            return protocol::makeResponse(request, 440);
        }
        return server.answerDefault(request);
    };
    ClientSession session(ioContext, makeSessionConfig(server), events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.getRegisteredCount() == 2; }));
    CHECK(server.connections.size() == 2);
    CHECK(server.getRequests("REGISTER").size() == 2);
    CHECK(isStrictlyIncreasing(getRequestFrameIds(server)));
}

void testUnansweredPingBreaksConnection() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    const bool isPingSilent = true;
    server.answer = [&](const protocol::Frame& request) -> std::optional<protocol::Frame> {
        if (request.command == "PING" && isPingSilent) return std::nullopt;
        return server.answerDefault(request);
    };
    ClientSession session(ioContext, makeSessionConfig(server), events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }));
    CHECK(runUntil(ioContext, [&] { return events.getRegisteredCount() == 2; }));
    CHECK(server.connections.size() == 2);
    CHECK(!events.errors.empty());
}

void testVersionRejectedRetriesSlowly() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    std::vector<std::chrono::steady_clock::time_point> registerTimes;
    server.answer = [&](const protocol::Frame& request) -> std::optional<protocol::Frame> {
        if (request.command != "REGISTER") return server.answerDefault(request);
        registerTimes.push_back(std::chrono::steady_clock::now());
        if (registerTimes.size() > 1) return server.answerDefault(request);
        protocol::Frame response = protocol::makeResponse(request, protocol::code::kVersionNotSupported);
        response.args = {{"error", "version 2 only"}, {"versions", "2"}};
        return response;
    };
    ClientSession session(ioContext, makeSessionConfig(server), events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }, 2000ms));
    CHECK(registerTimes.size() == 2);
    CHECK(registerTimes[1] - registerTimes[0] >= 400ms);
    CHECK(std::find(events.connectionStates.begin(), events.connectionStates.end(),
                    ClientConnectionState::VersionRejected) != events.connectionStates.end());
    CHECK(!events.errors.empty());
}

// A registered session against a server that can hold back its mute/deaf answers.
struct SessionFixture {
    asio::io_context ioContext;
    FakeRaptorServer server{ioContext};
    RecordingEvents events;
    bool isStateSilent = false;
    std::unique_ptr<ClientSession> session;

    SessionFixture() {
        server.answer = [this](const protocol::Frame& request) -> std::optional<protocol::Frame> {
            const bool isStateCommand = request.commandClass == 2 || request.commandClass == 4;
            if (isStateCommand && isStateSilent) return std::nullopt;
            return server.answerDefault(request);
        };
        session = std::make_unique<ClientSession>(ioContext, makeSessionConfig(server), events);
        session->start();
        CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }));
    }
};

void testMuteRetriesUntilAnswered() {
    SessionFixture fixture;
    fixture.isStateSilent = true;
    fixture.session->setMute("stage", true);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("MUTE").size() >= 3; }));
    CHECK(fixture.events.getGroup("stage").isMuted);
    fixture.isStateSilent = false;
    fixture.server.muteByGroup["foh"] = false; // changed at the server meanwhile
    CHECK(runUntil(fixture.ioContext, [&] { return !fixture.events.getGroup("foh").isMuted; }));
    const std::size_t muteCount = fixture.server.getRequests("MUTE").size();
    runFor(fixture.ioContext, 150ms);
    CHECK(fixture.server.getRequests("MUTE").size() == muteCount);
    CHECK(fixture.events.isRegistered());
    CHECK(fixture.events.getGroup("stage").isMuted);
    for (const auto& muteRequest : fixture.server.getRequests("MUTE")) CHECK(*muteRequest.getArg("group") == "stage");
    CHECK(fixture.server.muteByGroup["stage"]);
    CHECK(isStrictlyIncreasing(getRequestFrameIds(fixture.server)));
}

void testPendingMuteWinsOverConfChg() {
    SessionFixture fixture;
    fixture.isStateSilent = true;
    fixture.session->setMute("stage", true);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("MUTE").size() >= 1; }));
    fixture.server.muteByGroup = {{"stage", false}, {"foh", false}};
    const std::uint32_t confFrameId = fixture.server.sendRequest(makeRequest("CONF-CHG", 3, 1, fixture.server.getConfigArgs()));
    CHECK(runUntil(fixture.ioContext, [&] { return !fixture.server.receivedResponses.empty(); }));
    CHECK(fixture.server.receivedResponses[0].frameId == confFrameId);
    CHECK(*fixture.server.receivedResponses[0].responseCode == 0);
    CHECK(fixture.events.configs.size() == 2);
    CHECK(fixture.events.getGroup("stage").isMuted);
    CHECK(!fixture.events.getGroup("foh").isMuted);
    fixture.isStateSilent = false;
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.muteByGroup["stage"]; }));
    runFor(fixture.ioContext, 30ms);
    CHECK(fixture.events.getGroup("stage").isMuted);
}

void testReplacedStateAttemptResponseIsIgnored() {
    SessionFixture fixture;
    fixture.isStateSilent = true;
    fixture.session->setMute("stage", true);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("MUTE").size() >= 1; }));
    const protocol::Frame replacedRequest = fixture.server.getRequests("MUTE")[0];
    fixture.session->setMute("stage", false);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("UNMUTE").size() >= 1; }));
    protocol::Frame lateResponse = protocol::makeResponse(replacedRequest, 500);
    lateResponse.args = {{"groups", "stage,foh"}, {"groups.stage.mute", "1"}, {"groups.foh.mute", "0"}};
    fixture.server.writeFrame(*fixture.server.connections.back(), lateResponse);
    runFor(fixture.ioContext, 40ms);
    CHECK(fixture.events.errors.empty());
    CHECK(fixture.events.getGroup("foh").isMuted);
    CHECK(!fixture.events.getGroup("stage").isMuted);
}

void testServerUnmuteSkipsPendingGroup() {
    SessionFixture fixture;
    fixture.isStateSilent = true;
    fixture.session->setMute("stage", true);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("MUTE").size() >= 1; }));
    const std::uint32_t unmuteFrameId = fixture.server.sendRequest(makeRequest("UNMUTE", 2, 6));
    CHECK(runUntil(fixture.ioContext, [&] { return !fixture.server.receivedResponses.empty(); }));
    CHECK(fixture.server.receivedResponses[0].frameId == unmuteFrameId);
    CHECK(*fixture.server.receivedResponses[0].responseCode == 0);
    CHECK(fixture.events.getGroup("stage").isMuted);
    CHECK(!fixture.events.getGroup("foh").isMuted);
}

void testServerDeafAppliesWithoutPendingSlot() {
    SessionFixture fixture;
    fixture.server.sendRequest(makeRequest("DEAF", 2, 7, {{"group", "foh"}}));
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.events.getGroup("foh").isDeaf; }));
    CHECK(!fixture.events.getGroup("stage").isDeaf);
}

void testAllGroupsSlotSplitsOnGroupCommand() {
    SessionFixture fixture;
    fixture.isStateSilent = true;
    fixture.session->setDeaf(std::nullopt, true);
    fixture.session->setDeaf("foh", false);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("UNDEAF").size() >= 2; }));
    CHECK(fixture.events.getGroup("stage").isDeaf);
    CHECK(!fixture.events.getGroup("foh").isDeaf);
    fixture.isStateSilent = false;
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.deafByGroup["stage"]; }));
    runFor(fixture.ioContext, 100ms);
    CHECK(fixture.server.deafByGroup["stage"]);
    CHECK(!fixture.server.deafByGroup["foh"]);
    CHECK(fixture.events.getGroup("stage").isDeaf);
    CHECK(!fixture.events.getGroup("foh").isDeaf);
}

void testAllGroupsSlotKeptBeforeFirstRegister() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    server.muteByGroup = {{"stage", false}, {"foh", false}};
    ClientSession session(ioContext, makeSessionConfig(server), events);
    session.setMute(std::nullopt, true);
    session.setMute("stage", false);
    session.start();
    CHECK(runUntil(ioContext, [&] { return server.getRequests("UNMUTE").size() >= 1; }));
    CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }));
    runFor(ioContext, 100ms);
    const auto muteRequests = server.getRequests("MUTE");
    CHECK(!muteRequests.empty());
    CHECK(muteRequests[0].getArg("group") == nullptr);
    CHECK(muteRequests[0].frameId < server.getRequests("UNMUTE")[0].frameId);
    CHECK(!server.muteByGroup["stage"]);
    CHECK(server.muteByGroup["foh"]);
    CHECK(!events.getGroup("stage").isMuted);
    CHECK(events.getGroup("foh").isMuted);
}

void testPendingSlotsSurviveReregister() {
    SessionFixture fixture;
    fixture.isStateSilent = true;
    fixture.session->setMute("stage", true);
    fixture.session->setDeaf("foh", true);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("DEAF").size() >= 1; }));
    fixture.server.stop();
    fixture.server.groupIds = {"stage"};
    fixture.server.restart();
    const std::size_t requestCountBefore = fixture.server.receivedRequests.size();
    fixture.isStateSilent = false;
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.events.getRegisteredCount() == 2; }));
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.muteByGroup["stage"]; }));
    runFor(fixture.ioContext, 100ms);
    std::size_t deafAfterCount = 0;
    for (std::size_t index = requestCountBefore; index < fixture.server.receivedRequests.size(); ++index) {
        deafAfterCount += fixture.server.receivedRequests[index].command == "DEAF" ? 1 : 0;
    }
    CHECK(deafAfterCount == 0);
    CHECK(fixture.events.getGroup("stage").isMuted);
}

void testSendToResentAfterReregister() {
    SessionFixture fixture;
    fixture.session->startSendTo({.groupId = "foh", .isExclusive = true});
    CHECK(runUntil(fixture.ioContext, [&] {
        return !fixture.events.sendStatuses.empty() && !fixture.events.sendStatuses.back().isPending;
    }));
    const auto sendTos = fixture.server.getRequests("SEND-TO");
    CHECK(sendTos.size() == 1);
    CHECK(*sendTos[0].getArg("group") == "foh");
    CHECK(*sendTos[0].getArg("exclusive") == "1");
    CHECK(sendTos[0].getArg("client") == nullptr);
    CHECK(fixture.events.sendStatuses.back().target->groupId == "foh");

    fixture.server.stop();
    fixture.server.restart();
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("SEND-TO").size() == 2; }));
    CHECK(fixture.events.getRegisteredCount() == 2);
    CHECK(fixture.server.receivedRequests.back().command == "SEND-TO");

    fixture.session->stopSendTo();
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("SEND-STOP").size() == 1; }));
    CHECK(runUntil(fixture.ioContext, [&] { return !fixture.events.sendStatuses.back().isPending; }));
    CHECK(!fixture.events.sendStatuses.back().target);
    fixture.server.stop();
    fixture.server.restart();
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.events.getRegisteredCount() == 3; }));
    runFor(fixture.ioContext, 100ms);
    CHECK(fixture.server.getRequests("SEND-TO").size() == 2);
}

void testSendToNotFoundClearsTalk() {
    SessionFixture fixture;
    fixture.server.answer = [&](const protocol::Frame& request) -> std::optional<protocol::Frame> {
        if (request.command == "SEND-TO") return protocol::makeResponse(request, protocol::code::kNotFound);
        return fixture.server.answerDefault(request);
    };
    fixture.session->startSendTo({.clientId = kBen});
    CHECK(runUntil(fixture.ioContext, [&] {
        return !fixture.events.sendStatuses.empty() && fixture.events.sendStatuses.back().errorCode.has_value();
    }));
    const SendToStatus& latestStatus = fixture.events.sendStatuses.back();
    CHECK(*latestStatus.errorCode == protocol::code::kNotFound);
    CHECK(!latestStatus.target);
    CHECK(!latestStatus.isPending);
    CHECK(*fixture.server.getRequests("SEND-TO")[0].getArg("client") == kBen);
    runFor(fixture.ioContext, 100ms);
    CHECK(fixture.server.getRequests("SEND-TO").size() == 1);
}

void testNoSessionOnCommandBreaksConnection() {
    SessionFixture fixture;
    bool isNoSessionAnswered = false;
    fixture.server.answer = [&](const protocol::Frame& request) -> std::optional<protocol::Frame> {
        const bool isCommand = request.commandClass == 2 || request.commandClass == 4;
        if (isCommand && !isNoSessionAnswered) {
            isNoSessionAnswered = true;
            return protocol::makeResponse(request, 440);
        }
        return fixture.server.answerDefault(request);
    };
    fixture.session->setMute("stage", true);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.events.getRegisteredCount() == 2; }));
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.muteByGroup["stage"]; }));
    CHECK(fixture.events.getGroup("stage").isMuted);
    for (const std::string& errorText : fixture.events.errors) CHECK(errorText.find("refused") == std::string::npos);

    isNoSessionAnswered = false;
    fixture.session->startSendTo({.groupId = "foh"});
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.events.getRegisteredCount() == 3; }));
    CHECK(runUntil(fixture.ioContext, [&] {
        return !fixture.events.sendStatuses.empty() && !fixture.events.sendStatuses.back().isPending;
    }));
    CHECK(!fixture.events.sendStatuses.back().errorCode);
    CHECK(fixture.events.sendStatuses.back().target->groupId == "foh");
    CHECK(fixture.server.getRequests("SEND-TO").size() == 2);
}

void testInvalidConfChgIsRefused() {
    SessionFixture fixture;
    auto configArgs = fixture.server.getConfigArgs();
    for (auto& [key, valueText] : configArgs) {
        if (key == "audio.sampleRate") valueText = "0";
    }
    const std::uint32_t confFrameId = fixture.server.sendRequest(makeRequest("CONF-CHG", 3, 1, configArgs));
    CHECK(runUntil(fixture.ioContext, [&] { return !fixture.server.receivedResponses.empty(); }));
    CHECK(fixture.server.receivedResponses[0].frameId == confFrameId);
    CHECK(*fixture.server.receivedResponses[0].responseCode == 422);
    CHECK(fixture.server.receivedResponses[0].getArg("error") != nullptr);
    CHECK(fixture.events.configs.size() == 1);
    CHECK(fixture.events.configs[0].audio.sampleRate == 12000);
    CHECK(!fixture.events.errors.empty());
    CHECK(fixture.events.isRegistered());
}

void testInvalidRegisterConfigRetries() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    bool isConfigSpoiled = true;
    server.answer = [&](const protocol::Frame& request) -> std::optional<protocol::Frame> {
        std::optional<protocol::Frame> response = server.answerDefault(request);
        if (request.command == "REGISTER" && isConfigSpoiled) {
            isConfigSpoiled = false;
            response->args.emplace_back("jitter.storeChunks", "0");
        }
        return response;
    };
    ClientSession session(ioContext, makeSessionConfig(server), events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.getRegisteredCount() == 1 && server.getRequests("REGISTER").size() == 2; }));
    CHECK(events.configs.size() == 1);
    CHECK(events.rtpTargets.size() == 1);
    CHECK(!events.errors.empty());
}

void testServerAlarmEvent() {
    SessionFixture fixture;
    const std::uint32_t alarmFrameId = fixture.server.sendRequest(makeRequest("ALARM", 4, 3, {{"from", kBen}, {"duration", "5"}}));
    fixture.server.sendRequest(makeRequest("ALARM", 4, 3, {{"from", kBen}, {"duration", "61"}}));
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.receivedResponses.size() == 2; }));
    CHECK(fixture.server.receivedResponses[0].frameId == alarmFrameId);
    CHECK(*fixture.server.receivedResponses[0].responseCode == 0);
    CHECK(*fixture.server.receivedResponses[1].responseCode == 422);
    CHECK((fixture.events.alarms == std::vector<std::pair<std::string, std::uint32_t>>{{kBen, 5}}));
}

void testSendAlarm() {
    SessionFixture fixture;
    fixture.session->sendAlarm(kBen, 10);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getRequests("ALARM").size() == 1; }));
    const protocol::Frame alarmRequest = fixture.server.getRequests("ALARM")[0];
    CHECK(*alarmRequest.getArg("client") == kBen);
    CHECK(*alarmRequest.getArg("duration") == "10");
}

// A client.hcl in a fresh temp directory, removed with the object.
struct TempClientConfig {
    std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("interkom_client_session_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::string path = (directory / "client.hcl").string();

    TempClientConfig() {
        std::filesystem::create_directories(directory);
        std::ofstream(path) << "# my settings\nclient {\n  id = \"" << kAnna << "\"\n  volume = 100 # loud\n  gain = 100\n}\n";
    }
    ~TempClientConfig() { std::filesystem::remove_all(directory); }

    std::string readText() const {
        std::ifstream file(path);
        std::stringstream text;
        text << file.rdbuf();
        return text.str();
    }
};

void testServerVolumeAndGainAreSaved() {
    TempClientConfig tempConfig;
    ClientConfigFile::LoadResult loaded = ClientConfigFile::loadFile(tempConfig.path);
    CHECK(loaded.isOk());
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    ClientSession session(ioContext, makeSessionConfig(server), events, &*loaded.file);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }));
    server.sendRequest(makeRequest("SET-VOLUME", 2, 1, {{"volume", "80"}}));
    server.sendRequest(makeRequest("SET-GAIN", 2, 2, {{"gain", "120"}}));
    server.sendRequest(makeRequest("SET-GAIN", 2, 2, {{"gain", "201"}}));
    CHECK(runUntil(ioContext, [&] { return server.receivedResponses.size() == 3; }));
    CHECK(*server.receivedResponses[0].responseCode == 0);
    CHECK(*server.receivedResponses[1].responseCode == 0);
    CHECK(*server.receivedResponses[2].responseCode == 422);
    CHECK((events.volumes == std::vector<std::uint32_t>{80}));
    CHECK((events.gains == std::vector<std::uint32_t>{120}));
    CHECK(loaded.file->getSettings().volume == 80);

    const std::string savedText = tempConfig.readText();
    CHECK(savedText.find("volume = 80 # loud") != std::string::npos);
    CHECK(savedText.find("gain = 120") != std::string::npos);
    CHECK(savedText.find("# my settings") != std::string::npos);
}

void testVolumeSaveFailureAnswers500() {
    TempClientConfig tempConfig;
    ClientConfigFile::LoadResult loaded = ClientConfigFile::loadFile(tempConfig.path);
    CHECK(loaded.isOk());
    namespace fs = std::filesystem;
    fs::permissions(tempConfig.path, fs::perms::owner_read);
    fs::permissions(tempConfig.directory, fs::perms::owner_read | fs::perms::owner_exec);
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    ClientSession session(ioContext, makeSessionConfig(server), events, &*loaded.file);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }));
    server.sendRequest(makeRequest("SET-VOLUME", 2, 1, {{"volume", "80"}}));
    CHECK(runUntil(ioContext, [&] { return server.receivedResponses.size() == 1; }));
    fs::permissions(tempConfig.directory, fs::perms::owner_all);
    CHECK(*server.receivedResponses[0].responseCode == 500);
    CHECK(server.receivedResponses[0].getArg("error") != nullptr);
    CHECK((events.volumes == std::vector<std::uint32_t>{80}));
    CHECK(!events.errors.empty());
}

void testServerByeReconnects() {
    SessionFixture fixture;
    fixture.server.sendRequest(makeRequest("BYE", 1, 3, {{"clientId", kAnna}, {"reason", "shutdown"}}));
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.events.getRegisteredCount() == 2; }));
    CHECK(fixture.server.receivedResponses.size() == 1);
    CHECK(*fixture.server.receivedResponses[0].responseCode == 0);
    CHECK(fixture.server.connections.size() == 2);
}

void testUnknownServerCommandGets501() {
    SessionFixture fixture;
    fixture.server.sendRequest(makeRequest("REGISTER", 1, 1));
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.receivedResponses.size() == 1; }));
    CHECK(*fixture.server.receivedResponses[0].responseCode == protocol::code::kUnknownCommand);
}

void testStopSendsBye() {
    SessionFixture fixture;
    fixture.session->stop();
    CHECK(runUntil(fixture.ioContext, [&] {
        return fixture.events.connectionStates.back() == ClientConnectionState::Stopped;
    }));
    CHECK(fixture.server.getRequests("BYE").size() == 1);
    CHECK(*fixture.server.getRequests("BYE")[0].getArg("clientId") == kAnna);
    CHECK(runUntil(fixture.ioContext, [&] { return fixture.server.getOpenConnectionCount() == 0; }));
    runFor(fixture.ioContext, 100ms);
    CHECK(fixture.server.connections.size() == 1);
}

void testFrameIdWrapRenewsInstance() {
    asio::io_context ioContext;
    FakeRaptorServer server(ioContext);
    RecordingEvents events;
    ClientSessionConfig sessionConfig = makeSessionConfig(server);
    sessionConfig.initialFrameId = 4294967293u;
    ClientSession session(ioContext, sessionConfig, events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.getRegisteredCount() == 2; }));
    const auto registers = server.getRequests("REGISTER");
    CHECK(registers[0].frameId == 4294967294u);
    CHECK(registers[1].frameId == 1);
    CHECK(*registers[0].getArg("instance") != *registers[1].getArg("instance"));
    CHECK(*registers[1].getArg("instance") == session.getInstance());
}

// The real server control side with a fake mix graph, on the test's io_context.
struct RealServer {
    asio::io_context& ioContext;
    ServerSettings settings;
    StateDb stateDb;
    FakeGraph graph;
    control::ControlServer controlServer{ioContext, control::ControlServerConfig{"127.0.0.1", 0, 300ms, 20ms}};
    control::SessionRegistry registry{300s, [this](const std::string& clientId) {
        return settings.findClient(clientId) != nullptr;
    }};
    ServerCore core{settings, stateDb, graph, ServerCoreOptions{.writeLog = [](const std::string&) {}}};
    control::ServerProtocol protocol{controlServer, registry, core, 5004, [] { return std::chrono::steady_clock::now(); }};
    ServerCommands commands{controlServer, registry, settings, stateDb, core,
                            [] { return std::chrono::steady_clock::now(); }, [](const std::string&) {}};
    ServerControlHandler handler{protocol, core, commands};

    static ServerSettings loadSettings() {
        const std::string serverText = "client \"" + kAnna + "\" { name = \"Anna\" }\nclient \"" + kBen +
                                       "\" { name = \"Ben\" }\ngroup \"stage\" {\n  name = \"Stage\"\n  members = [\"" +
                                       kAnna + "\", \"" + kBen + "\"]\n}\n";
        ServerLoadResult loaded = ServerConfigFile::parse(serverText, "server.hcl");
        CHECK(loaded.isOk());
        return *loaded.settings;
    }
    static StateDb loadState() {
        StateLoadResult loaded = StateDb::parse("", "state.hcl");
        CHECK(loaded.isOk());
        return std::move(*loaded.db);
    }

    explicit RealServer(asio::io_context& io) : ioContext(io), settings(loadSettings()), stateDb(loadState()) {
        stateDb.setSaveFunction([](const hcl::HclDocument&, const std::string&) { return std::optional<hcl::HclError>{}; });
        controlServer.start(handler);
    }
    ~RealServer() { controlServer.stop(); }
};

void testAgainstRealServer() {
    asio::io_context ioContext;
    RealServer server(ioContext);
    RecordingEvents events;
    ClientSessionConfig sessionConfig;
    sessionConfig.clientId = kAnna;
    sessionConfig.serverHost = "127.0.0.1";
    sessionConfig.serverPort = server.controlServer.getLocalPort();
    sessionConfig.tickInterval = 5ms;
    ClientSession session(ioContext, sessionConfig, events);
    session.start();
    CHECK(runUntil(ioContext, [&] { return events.isRegistered(); }));
    CHECK(events.configs[0].isKnown);
    CHECK(events.configs[0].name == "Anna");
    CHECK(events.configs[0].groups.size() == 1);
    CHECK((events.configs[0].clients == std::vector<ClientPeer>{{kBen, "Ben"}}));

    session.setMute("stage", true);
    CHECK(runUntil(ioContext, [&] { return server.stateDb.getGroupState(kAnna, "stage").mute; }));
    CHECK(events.getGroup("stage").isMuted);

    CHECK(server.commands.requestClientState(kAnna, control::StateKind::Mute, "stage", false) == 0);
    CHECK(runUntil(ioContext, [&] { return !events.getGroup("stage").isMuted; }));

    session.startSendTo({.clientId = kBen});
    CHECK(runUntil(ioContext, [&] {
        return !events.sendStatuses.empty() && !events.sendStatuses.back().isPending;
    }));
    CHECK(events.sendStatuses.back().target.has_value());

    CHECK(server.commands.requestClientVolume(kAnna, 70));
    CHECK(runUntil(ioContext, [&] { return events.volumes == std::vector<std::uint32_t>{70}; }));
    CHECK(events.errors.empty());
}

} // namespace

int main() {
    testParseClientConfig();
    testRegisterAndConfig();
    testFixedRtpPortIsSent();
    testPingsAtConfiguredInterval();
    testServerRestartReregisters();
    testNoSessionReregisters();
    testUnansweredPingBreaksConnection();
    testVersionRejectedRetriesSlowly();
    testMuteRetriesUntilAnswered();
    testPendingMuteWinsOverConfChg();
    testReplacedStateAttemptResponseIsIgnored();
    testServerUnmuteSkipsPendingGroup();
    testServerDeafAppliesWithoutPendingSlot();
    testAllGroupsSlotSplitsOnGroupCommand();
    testAllGroupsSlotKeptBeforeFirstRegister();
    testPendingSlotsSurviveReregister();
    testSendToResentAfterReregister();
    testSendToNotFoundClearsTalk();
    testNoSessionOnCommandBreaksConnection();
    testInvalidConfChgIsRefused();
    testInvalidRegisterConfigRetries();
    testServerAlarmEvent();
    testSendAlarm();
    testServerVolumeAndGainAreSaved();
    testVolumeSaveFailureAnswers500();
    testServerByeReconnects();
    testUnknownServerCommandGets501();
    testStopSendsBye();
    testFrameIdWrapRenewsInstance();
    testAgainstRealServer();
    std::cout << "client_session_test ok\n";
    return 0;
}
