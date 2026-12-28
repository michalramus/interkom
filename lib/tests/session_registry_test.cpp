// Session registry: REGISTER validation, replacement, SSRC conflicts, ping, bye, expiry, frame ids.

#include "check.hpp"
#include "control/SessionRegistry.hpp"
#include "protocol/Frame.hpp"

#include <chrono>
#include <iostream>
#include <string>

namespace {

using namespace control;
using namespace std::chrono_literals;

const char* const kUuidAnna = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const char* const kUuidBen = "a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01";
const char* const kUuidStranger = "7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f";

const SteadyTime kStartTime = SteadyTime{} + 1000s;

SessionRegistry makeRegistry() {
    return SessionRegistry(300s, [](const std::string& clientId) { return clientId != kUuidStranger; });
}

RegisterRequest makeRequest(const std::string& clientId, std::uint32_t ssrc, const std::string& instance = "9c4e7a1b5d2f8036") {
    RegisterRequest request;
    request.type = ClientType::Desktop;
    request.clientId = clientId;
    request.rtpPort = 40000;
    request.ssrc = ssrc;
    request.link = LinkType::Wifi;
    request.appVersion = "2.0.0";
    request.instance = instance;
    return request;
}

protocol::Frame makeRegisterFrame() {
    protocol::DecodeResult decoded = protocol::decode(
        "RAPTOR:1:1|REGISTER-1-1-7~type:desktop~clientId:3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13~rtpPort:40000"
        "~ssrc:2864434397~link:wifi~appVersion:2.0.0~instance:9c4e7a1b5d2f8036");
    CHECK(decoded.isOk());
    return *decoded.frame;
}

void setArg(protocol::Frame& frame, const std::string& key, const std::string& value) {
    for (auto& arg : frame.args) {
        if (arg.first == key) {
            arg.second = value;
            return;
        }
    }
    frame.args.emplace_back(key, value);
}

void removeArg(protocol::Frame& frame, const std::string& key) {
    std::erase_if(frame.args, [&](const auto& arg) { return arg.first == key; });
}

void testParseValidRegister() {
    RegisterParseResult parsed = parseRegisterArgs(makeRegisterFrame());
    CHECK(parsed.request.has_value());
    CHECK(parsed.request->type == ClientType::Desktop);
    CHECK(parsed.request->clientId == kUuidAnna);
    CHECK(parsed.request->rtpPort == 40000);
    CHECK(parsed.request->ssrc == 2864434397u);
    CHECK(parsed.request->link == LinkType::Wifi);
    CHECK(parsed.request->appVersion == "2.0.0");
    CHECK(parsed.request->instance == "9c4e7a1b5d2f8036");
}

void testParseIgnoresUnknownKeys() {
    protocol::Frame frame = makeRegisterFrame();
    setArg(frame, "future", "x");
    CHECK(parseRegisterArgs(frame).request.has_value());
}

void testParseRejectsInvalidArgs() {
    const std::pair<const char*, const char*> kBadArgs[] = {
        {"type", "phone"},       {"type", ""},          {"clientId", "not-a-uuid"},
        {"clientId", "3F2B8C1E-9D4A-4E7B-8F21-6C5D0A9B7E13"},
        {"rtpPort", "0"},        {"rtpPort", "65536"},  {"rtpPort", "01"},
        {"ssrc", "0"},           {"ssrc", "4294967296"}, {"ssrc", "-1"},
        {"link", "lte"},         {"instance", ""},
    };
    for (const auto& [key, value] : kBadArgs) {
        protocol::Frame frame = makeRegisterFrame();
        setArg(frame, key, value);
        RegisterParseResult parsed = parseRegisterArgs(frame);
        CHECK(!parsed.request.has_value());
        CHECK(!parsed.errorMessage.empty());
    }
    for (const char* key : {"type", "clientId", "ssrc", "link", "appVersion", "instance"}) {
        protocol::Frame frame = makeRegisterFrame();
        removeArg(frame, key);
        CHECK(!parseRegisterArgs(frame).request.has_value());
    }
}

void testParseWithoutRtpPortLearnsPort() {
    protocol::Frame frame = makeRegisterFrame();
    removeArg(frame, "rtpPort");
    RegisterParseResult parsed = parseRegisterArgs(frame);
    CHECK(parsed.request.has_value());
    CHECK(!parsed.request->rtpPort.has_value());
}

void testSessionKeepsFixedRtpPort() {
    SessionRegistry registry = makeRegistry();
    RegisterRequest fixedRequest = makeRequest(kUuidAnna, 111);
    CHECK(registry.registerClient(1, fixedRequest, "10.0.0.5", kStartTime).session->rtpPort == std::optional<std::uint16_t>(40000));
    RegisterRequest learnedRequest = makeRequest(kUuidBen, 222);
    learnedRequest.rtpPort.reset();
    CHECK(!registry.registerClient(2, learnedRequest, "10.0.0.6", kStartTime).session->rtpPort.has_value());
}

void testParseAcceptsEnums() {
    protocol::Frame frame = makeRegisterFrame();
    setArg(frame, "type", "hardware");
    setArg(frame, "link", "ethernet");
    setArg(frame, "appVersion", "");
    RegisterParseResult parsed = parseRegisterArgs(frame);
    CHECK(parsed.request.has_value());
    CHECK(parsed.request->type == ClientType::Hardware);
    CHECK(parsed.request->link == LinkType::Ethernet);
    setArg(frame, "type", "web");
    CHECK(parseRegisterArgs(frame).request->type == ClientType::Web);
}

void testRegisterCreatesSession() {
    SessionRegistry registry = makeRegistry();
    RegisterOutcome outcome = registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    CHECK(outcome.responseCode == 0);
    CHECK(outcome.session.has_value());
    CHECK(!outcome.replacedSession.has_value());
    CHECK(outcome.session->clientId == kUuidAnna);
    CHECK(outcome.session->connectionId == ConnectionId{1});
    CHECK(outcome.session->peerAddress == "10.0.0.5");
    CHECK(outcome.session->ssrc == 111);
    CHECK(outcome.session->isKnown);
    CHECK(registry.getSessionCount() == 1);
    CHECK(registry.findSession(kUuidAnna) != nullptr);
    CHECK(registry.findSessionByConnection(1)->clientId == kUuidAnna);
}

void testEverySessionGetsNewNumber() {
    SessionRegistry registry = makeRegistry();
    const std::uint64_t firstNumber = registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime).session->sessionNumber;
    const std::uint64_t secondNumber = registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime).session->sessionNumber;
    const std::uint64_t benNumber = registry.registerClient(2, makeRequest(kUuidBen, 222), "10.0.0.6", kStartTime).session->sessionNumber;
    CHECK(firstNumber != secondNumber && secondNumber != benNumber && firstNumber != benNumber);
    CHECK(registry.findSession(kUuidAnna)->sessionNumber == secondNumber);
}

void testUnknownClientGetsSession() {
    SessionRegistry registry = makeRegistry();
    RegisterOutcome outcome = registry.registerClient(1, makeRequest(kUuidStranger, 111), "10.0.0.5", kStartTime);
    CHECK(outcome.responseCode == 0);
    CHECK(outcome.session.has_value());
    CHECK(!outcome.session->isKnown);
    CHECK(registry.findSession(kUuidStranger) != nullptr);
}

void testReRegisterReplaces() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    RegisterOutcome outcome = registry.registerClient(2, makeRequest(kUuidAnna, 222), "10.0.0.6", kStartTime + 5s);
    CHECK(outcome.responseCode == 0);
    CHECK(outcome.replacedSession.has_value());
    CHECK(outcome.replacedSession->connectionId == ConnectionId{1});
    CHECK(outcome.replacedSession->ssrc == 111);
    CHECK(outcome.session->ssrc == 222);
    CHECK(registry.getSessionCount() == 1);
    CHECK(registry.findSessionByConnection(1) == nullptr);
    CHECK(registry.findSessionByConnection(2)->ssrc == 222);
    // The old connection closing later leaves the new session bound.
    registry.detachConnection(1);
    CHECK(registry.findSession(kUuidAnna)->connectionId == ConnectionId{2});
}

void testSameClientMayReuseSsrc() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    RegisterOutcome outcome = registry.registerClient(2, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    CHECK(outcome.responseCode == 0);
    CHECK(outcome.replacedSession.has_value());
}

void testSsrcConflictIs409() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    RegisterOutcome outcome = registry.registerClient(2, makeRequest(kUuidBen, 111), "10.0.0.6", kStartTime);
    CHECK(outcome.responseCode == code::kConflict);
    CHECK(!outcome.session.has_value());
    CHECK(registry.getSessionCount() == 1);
    CHECK(registry.findSessionByConnection(2) == nullptr);
    // A detached session still holds its SSRC.
    registry.detachConnection(1);
    CHECK(registry.registerClient(3, makeRequest(kUuidBen, 111), "10.0.0.6", kStartTime).responseCode == code::kConflict);
}

void testSsrcConflictKeepsExistingSessionOfRequester() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    registry.registerClient(2, makeRequest(kUuidBen, 222), "10.0.0.6", kStartTime);
    CHECK(registry.registerClient(3, makeRequest(kUuidBen, 111), "10.0.0.6", kStartTime).responseCode == code::kConflict);
    CHECK(registry.findSession(kUuidBen)->ssrc == 222);
    CHECK(registry.findSession(kUuidBen)->connectionId == ConnectionId{2});
}

void testConnectionSwitchingClientDetachesOldSession() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    registry.registerClient(1, makeRequest(kUuidBen, 222), "10.0.0.5", kStartTime);
    CHECK(registry.findSessionByConnection(1)->clientId == kUuidBen);
    CHECK(!registry.findSession(kUuidAnna)->connectionId.has_value());
}

void testPing() {
    SessionRegistry registry = makeRegistry();
    CHECK(registry.pingClient(1, kUuidAnna, kStartTime) == code::kNoSession);
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    CHECK(registry.pingClient(1, kUuidAnna, kStartTime + 1s) == 0);
    CHECK(registry.findSession(kUuidAnna)->lastPingTime == kStartTime + 1s);
    CHECK(registry.pingClient(1, kUuidBen, kStartTime) == code::kNoSession);
    CHECK(registry.pingClient(2, kUuidAnna, kStartTime) == code::kNoSession);
}

void testPingAfterReplaceIs440OnOldConnection() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    registry.registerClient(2, makeRequest(kUuidAnna, 222), "10.0.0.5", kStartTime);
    CHECK(registry.pingClient(1, kUuidAnna, kStartTime) == code::kNoSession);
    CHECK(registry.pingClient(2, kUuidAnna, kStartTime) == 0);
}

void testBye() {
    SessionRegistry registry = makeRegistry();
    CHECK(!registry.endSession(1, kUuidAnna).has_value());
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    CHECK(!registry.endSession(1, kUuidBen).has_value());
    CHECK(!registry.endSession(2, kUuidAnna).has_value());
    std::optional<Session> endedSession = registry.endSession(1, kUuidAnna);
    CHECK(endedSession.has_value());
    CHECK(endedSession->ssrc == 111);
    CHECK(registry.getSessionCount() == 0);
    CHECK(registry.findSessionByConnection(1) == nullptr);
    CHECK(registry.pingClient(1, kUuidAnna, kStartTime) == code::kNoSession);
    // The SSRC is free again.
    CHECK(registry.registerClient(2, makeRequest(kUuidBen, 111), "10.0.0.6", kStartTime).responseCode == 0);
}

void testDetachKeepsSession() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    registry.detachConnection(1);
    CHECK(registry.getSessionCount() == 1);
    CHECK(!registry.findSession(kUuidAnna)->connectionId.has_value());
    CHECK(registry.findSessionByConnection(1) == nullptr);
    RegisterOutcome outcome = registry.registerClient(2, makeRequest(kUuidAnna, 222), "10.0.0.5", kStartTime);
    CHECK(outcome.replacedSession.has_value());
    CHECK(!outcome.replacedSession->connectionId.has_value());
}

void testExpiry() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    registry.registerClient(2, makeRequest(kUuidBen, 222), "10.0.0.6", kStartTime);
    registry.detachConnection(2);
    registry.pingClient(1, kUuidAnna, kStartTime + 200s);
    CHECK(registry.expireSessions(kStartTime + 300s).empty());
    std::vector<Session> expiredSessions = registry.expireSessions(kStartTime + 301s);
    CHECK(expiredSessions.size() == 1);
    CHECK(expiredSessions[0].clientId == kUuidBen);
    CHECK(registry.getSessionCount() == 1);
    expiredSessions = registry.expireSessions(kStartTime + 501s);
    CHECK(expiredSessions.size() == 1);
    CHECK(expiredSessions[0].clientId == kUuidAnna);
    CHECK(expiredSessions[0].connectionId == ConnectionId{1});
    CHECK(registry.findSessionByConnection(1) == nullptr);
    CHECK(registry.getSessionCount() == 0);
}

void testFrameIdStore() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111, "aaaa"), "10.0.0.5", kStartTime);
    CHECK(!registry.getHighestFrameId(kUuidAnna, StateKind::Mute, "stage").has_value());
    registry.setHighestFrameId(kUuidAnna, StateKind::Mute, "stage", 17);
    registry.setHighestFrameId(kUuidAnna, StateKind::Deaf, "stage", 5);
    CHECK(registry.getHighestFrameId(kUuidAnna, StateKind::Mute, "stage") == 17u);
    CHECK(registry.getHighestFrameId(kUuidAnna, StateKind::Deaf, "stage") == 5u);
    CHECK(!registry.getHighestFrameId(kUuidAnna, StateKind::Mute, "foh").has_value());
    CHECK(!registry.getHighestFrameId(kUuidBen, StateKind::Mute, "stage").has_value());
}

void testSameInstanceKeepsFrameIds() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111, "aaaa"), "10.0.0.5", kStartTime);
    registry.setHighestFrameId(kUuidAnna, StateKind::Mute, "stage", 17);
    RegisterOutcome outcome = registry.registerClient(2, makeRequest(kUuidAnna, 222, "aaaa"), "10.0.0.5", kStartTime);
    CHECK(!outcome.isInstanceChanged);
    CHECK(registry.getHighestFrameId(kUuidAnna, StateKind::Mute, "stage") == 17u);
}

void testEndedSessionDropsFrameIds() {
    SessionRegistry registry = makeRegistry();
    registry.registerClient(1, makeRequest(kUuidAnna, 111), "10.0.0.5", kStartTime);
    registry.setHighestFrameId(kUuidAnna, StateKind::Mute, "stage", 17);
    registry.endSession(1, kUuidAnna);
    CHECK(!registry.getHighestFrameId(kUuidAnna, StateKind::Mute, "stage").has_value());

    registry.registerClient(2, makeRequest(kUuidBen, 222), "10.0.0.6", kStartTime);
    registry.setHighestFrameId(kUuidBen, StateKind::Deaf, "foh", 4);
    CHECK(registry.expireSessions(kStartTime + 301s).size() == 1);
    CHECK(!registry.getHighestFrameId(kUuidBen, StateKind::Deaf, "foh").has_value());
}

void testInstanceChangeClearsFrameIds() {
    SessionRegistry registry = makeRegistry();
    RegisterOutcome firstOutcome = registry.registerClient(1, makeRequest(kUuidAnna, 111, "aaaa"), "10.0.0.5", kStartTime);
    CHECK(!firstOutcome.isInstanceChanged);
    registry.setHighestFrameId(kUuidAnna, StateKind::Mute, "stage", 17);
    registry.setHighestFrameId(kUuidAnna, StateKind::Deaf, "foh", 4);
    RegisterOutcome outcome = registry.registerClient(2, makeRequest(kUuidAnna, 222, "bbbb"), "10.0.0.5", kStartTime);
    CHECK(outcome.isInstanceChanged);
    CHECK(!registry.getHighestFrameId(kUuidAnna, StateKind::Mute, "stage").has_value());
    CHECK(!registry.getHighestFrameId(kUuidAnna, StateKind::Deaf, "foh").has_value());
}

} // namespace

int main() {
    testParseValidRegister();
    testParseIgnoresUnknownKeys();
    testParseRejectsInvalidArgs();
    testParseWithoutRtpPortLearnsPort();
    testSessionKeepsFixedRtpPort();
    testParseAcceptsEnums();
    testRegisterCreatesSession();
    testEverySessionGetsNewNumber();
    testUnknownClientGetsSession();
    testReRegisterReplaces();
    testSameClientMayReuseSsrc();
    testSsrcConflictIs409();
    testSsrcConflictKeepsExistingSessionOfRequester();
    testConnectionSwitchingClientDetachesOldSession();
    testPing();
    testPingAfterReplaceIs440OnOldConnection();
    testBye();
    testDetachKeepsSession();
    testExpiry();
    testFrameIdStore();
    testSameInstanceKeepsFrameIds();
    testEndedSessionDropsFrameIds();
    testInstanceChangeClearsFrameIds();
    std::cout << "session_registry_test ok\n";
    return 0;
}
