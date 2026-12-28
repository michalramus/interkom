// Client protocol core against a scripted fake server on loopback TCP.

#include "check.hpp"
#include "client/ClientEffectiveConfig.hpp"
#include "client/ClientSession.hpp"
#include "config/ClientConfigFile.hpp"
#include "fake_raptor_server.hpp"

#include <asio.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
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
    std::cout << "client_session_test ok\n";
    return 0;
}
