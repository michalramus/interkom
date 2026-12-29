// v2 server commands against the commands.md examples: REGISTER, PING, BYE, state commands, TALKERS.

#include "check.hpp"
#include "server/v2/ServerCommandsV2.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using control::PeerRef;
using control::SteadyTime;

const std::string kAnnaId = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kBenId = "22222222-2222-4222-8222-222222222222";
const std::string kUnknownId = "33333333-3333-4333-8333-333333333333";
const std::string kInstance = "9c4e7a1b5d2f8036";
const std::string kIdsAnna = "~clientId:" + kAnnaId + "~instance:" + kInstance;

const std::string kConfigText = R"(group "Stage" {}
group "FOH" {}
group "Cam" {}
client "Anna" {
  id = ")" + kAnnaId + R"("
  key "Stage" {}
  key "FOH" {}
  key "Ben" {}
}
client "Ben" {
  id = ")" + kBenId + R"("
  key "Stage" {}
}
client "Cleo" {
  id = "44444444-4444-4444-8444-444444444444"
}
)";

const std::string kJitterArgs =
    "~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200"
    "~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1"
    "~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2"
    "~jitter.marginFromChunks:10~jitter.maxHoleChunks:8";

std::string makeKeyArgs(int index, const std::string& target, const std::string& type, bool isHearing, bool isTalking, int volume,
                        bool isAdhoc, bool autoJoin) {
    std::string prefix = "~keys." + std::to_string(index) + ".";
    return prefix + "target:" + target + prefix + "type:" + type + prefix + "hear:" + (isHearing ? "1" : "0") + prefix + "talk:" +
           (isTalking ? "1" : "0") + prefix + "volume:" + std::to_string(volume) + prefix + "adhoc:" + (isAdhoc ? "1" : "0") + prefix +
           "autoJoin:" + (autoJoin ? "1" : "0") + prefix + "autoTalk:0";
}

const std::string kStageKey = makeKeyArgs(1, "Stage", "group", true, false, 100, false, true);
const std::string kFohKey = makeKeyArgs(2, "FOH", "group", true, false, 80, false, true);
const std::string kBenKey = makeKeyArgs(3, "Ben", "client", true, false, 100, false, true);

// Records the server's requests; the test answers them.
struct FakeRequestSender : control::RequestSender {
    struct SentRequest {
        control::SessionKey session;
        protocol::Frame request;
        protocol::Delivery delivery;
        control::DeliveryCallback onResponse;
    };
    std::vector<SentRequest> sentRequests;
    std::vector<control::SessionKey> droppedSessions;
    std::vector<control::SessionKey> acceptedInstances;
    std::uint32_t nextFrameId = 1;

    control::RequestHandle sendRequest(const control::SessionKey& session, protocol::Frame request, protocol::Delivery delivery,
                                       control::DeliveryCallback onResponse) override {
        request.frameId = nextFrameId++;
        sentRequests.push_back({session, std::move(request), delivery, std::move(onResponse)});
        return sentRequests.size();
    }
    std::vector<control::RequestHandle> cancelledHandles;
    void cancelRequest(control::RequestHandle requestHandle) override { cancelledHandles.push_back(requestHandle); }
    void dropSessionRequests(const control::SessionKey& session) override { droppedSessions.push_back(session); }
    void acceptSessionInstance(const control::SessionKey& session) override { acceptedInstances.push_back(session); }

    // The text of the latest request sent.
    std::string getLatestText() const { return protocol::encodeV2(sentRequests.back().request); }
};

struct TempDir {
    fs::path path = fs::temp_directory_path() / ("server_v2_test_" + std::to_string(std::rand()));
    TempDir() { fs::create_directories(path); }
    ~TempDir() { fs::remove_all(path); }
};

struct Fixture {
    TempDir dir;
    v2::ServerSettings settings;
    std::optional<v2::KeyStateDb> keyStateDb;
    FakeRequestSender sender;
    SteadyTime now = SteadyTime{} + 1000s;
    std::optional<v2::ServerCommandsV2> server;
    std::vector<std::string> logLines;
    int configSeenCount = 0;
    std::optional<std::string> saveConfigError; // makes config saves fail
    int configSaveCount = 0;
    int failingConfigSaveNumber = 0; // makes only this config save fail, counted from 1
    PeerRef annaPeer = asio::ip::udp::endpoint(asio::ip::make_address("10.0.0.1"), 40000);
    PeerRef benPeer = asio::ip::udp::endpoint(asio::ip::make_address("10.0.0.2"), 40000);

    Fixture() {
        std::ofstream(dir.path / "state.hcl") << "client \"Anna\" {\n  key \"FOH\" {\n    volume = 80\n  }\n}\n";
        writeConfig(kConfigText);
        v2::ServerLoadResult loaded = v2::ServerConfigFile::parse(kConfigText, (dir.path / "server.hcl").string());
        if (!loaded.isOk()) std::cerr << *loaded.error << "\n";
        CHECK(loaded.isOk());
        settings = *loaded.settings;
        v2::KeyStateLoadResult state = v2::KeyStateDb::loadFile((dir.path / "state.hcl").string());
        CHECK(state.isOk());
        keyStateDb.emplace(std::move(*state.db));
        v2::ServerCommandsV2Options options;
        options.getNow = [this] { return now; };
        options.writeLog = [this](const std::string& line) { logLines.push_back(line); };
        options.configPath = getConfigPath();
        options.markConfigSeen = [this] { ++configSeenCount; };
        options.saveConfigDocument = [this](const hcl::HclDocument& document, const std::string& path) -> std::optional<hcl::HclError> {
            if (saveConfigError) return hcl::HclError{hcl::HclError::Kind::Io, *saveConfigError};
            if (++configSaveCount == failingConfigSaveNumber) return hcl::HclError{hcl::HclError::Kind::Io, "server.hcl: revert failed"};
            return document.saveFile(path);
        };
        server.emplace(settings, *keyStateDb, sender, options);
    }

    std::string getConfigPath() const { return (dir.path / "server.hcl").string(); }
    void writeConfig(const std::string& configText) const { std::ofstream(getConfigPath()) << configText; }
    std::string readConfig() const {
        std::ifstream configFile(getConfigPath());
        return {std::istreambuf_iterator<char>(configFile), {}};
    }
    bool hasLogLine(const std::string& text) const {
        return std::ranges::any_of(logLines, [&](const std::string& line) { return line.find(text) != std::string::npos; });
    }
    // Requests sent to one client with one command, oldest first.
    std::vector<std::string> getSentTexts(const std::string& clientId, const std::string& command) const {
        std::vector<std::string> sentTexts;
        for (const auto& sentRequest : sender.sentRequests) {
            if (sentRequest.session.clientId == clientId && sentRequest.request.command == command) {
                sentTexts.push_back(protocol::encodeV2(sentRequest.request));
            }
        }
        return sentTexts;
    }

    // The response text to a request text from a peer.
    std::string send(const PeerRef& peer, const std::string& requestText) {
        protocol::DecodeResult decoded = protocol::decodeDatagram(requestText);
        CHECK(decoded.isOk());
        std::optional<protocol::Frame> response = server->onRequest(peer, *decoded.frame);
        CHECK(response.has_value());
        response->frameId = decoded.frame->frameId;
        return protocol::encodeV2(*response);
    }

    std::string registerAnna(std::uint32_t frameId = 1, std::uint32_t ssrc = 2864434397u) {
        return send(annaPeer, "RAPTOR:2:" + std::to_string(frameId) + "|REGISTER-1-1-6~type:hardware~clientId:" + kAnnaId +
                                  "~ssrc:" + std::to_string(ssrc) + "~link:wifi~appVersion:2.0.0~instance:" + kInstance);
    }
    std::string registerBen(std::uint32_t ssrc = 1) {
        return send(benPeer, "RAPTOR:2:1|REGISTER-1-1-6~type:desktop~clientId:" + kBenId + "~ssrc:" + std::to_string(ssrc) +
                                 "~link:ethernet~appVersion:2.0.0~instance:b1");
    }
};

void testRegisterResponseMatchesExample() {
    Fixture fixture;
    CHECK(fixture.registerAnna() == "RAPTOR:2:1|0~REGISTER-1-1-51~serverRtpPort:5004~versions:2~known:1~name:Anna~audio.sampleRate:12000"
                                    "~audio.framesPerChunk:32~ping.intervalMs:1000" +
                                        kJitterArgs + "~keysRev:1~keys:3" + kStageKey + kFohKey + kBenKey +
                                        "~groups:Stage,FOH,Cam~clients:Ben,Cleo");
    CHECK(fixture.sender.acceptedInstances.size() == 1);
    // TALKERS follows the response, also when empty.
    CHECK(fixture.sender.getLatestText() == "RAPTOR:2:1|TALKERS-2-6-1~talkers:0");
    CHECK(fixture.sender.sentRequests.back().delivery == protocol::Delivery::Latest);
}

void testUnknownClientAndSsrcConflict() {
    Fixture fixture;
    CHECK(fixture.send(fixture.benPeer, "RAPTOR:2:1|REGISTER-1-1-6~type:hardware~clientId:" + kUnknownId +
                                            "~ssrc:5~link:wifi~appVersion:2.0.0~instance:u1") ==
          "RAPTOR:2:1|0~REGISTER-1-1-27~serverRtpPort:5004~versions:2~known:0~name:~audio.sampleRate:12000~audio.framesPerChunk:32"
          "~ping.intervalMs:1000" +
              kJitterArgs + "~keysRev:1~keys:0~groups:~clients:");
    CHECK(fixture.keyStateDb->getUnknownClients().contains(kUnknownId));
    CHECK(fixture.registerAnna(2, 5) == "RAPTOR:2:2|409~REGISTER-1-1-1~error:ssrc in use");
    CHECK(fixture.send(fixture.benPeer, "RAPTOR:2:2|JOIN-2-1-3~target:Stage~clientId:" + kUnknownId + "~instance:u1") ==
          "RAPTOR:2:2|403~JOIN-2-1-1~error:unknown client");
}

void testPingMovesPeerOnlyOnRisingFrameId() {
    Fixture fixture;
    fixture.registerAnna();
    PeerRef movedPeer = asio::ip::udp::endpoint(asio::ip::make_address("10.0.0.1"), 50000);
    CHECK(fixture.send(movedPeer, "RAPTOR:2:5|PING-1-2-2" + kIdsAnna) == "RAPTOR:2:5|0~PING-1-2-0");
    CHECK(fixture.server->getSessionPeer({kAnnaId, kInstance}) == movedPeer);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:4|PING-1-2-2" + kIdsAnna) == "RAPTOR:2:4|0~PING-1-2-0");
    CHECK(fixture.server->getSessionPeer({kAnnaId, kInstance}) == movedPeer);
    CHECK(fixture.send(movedPeer, "RAPTOR:2:6|PING-1-2-2~clientId:" + kAnnaId + "~instance:other") ==
          "RAPTOR:2:6|440~PING-1-2-1~error:no session for this client and instance");
}

void testPeerMoveLogsAndNotifiesRouting() {
    Fixture fixture;
    fixture.registerAnna();
    int routingChangeCount = 0;
    fixture.server->setRoutingChangedCallback([&] { ++routingChangeCount; });
    fixture.send(fixture.annaPeer, "RAPTOR:2:2|PING-1-2-2" + kIdsAnna);
    CHECK(routingChangeCount == 0);
    PeerRef movedPeer = asio::ip::udp::endpoint(asio::ip::make_address("10.0.0.9"), 50000);
    fixture.send(movedPeer, "RAPTOR:2:3|PING-1-2-2" + kIdsAnna);
    CHECK(routingChangeCount == 1);
    CHECK(fixture.hasLogLine("client Anna: moved 10.0.0.1:40000 -> 10.0.0.9:50000"));
}

void testJoinAdhocLifecycle() {
    Fixture fixture;
    fixture.registerAnna();
    std::string camKey = makeKeyArgs(4, "Cam", "group", true, false, 100, true, false);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:3|JOIN-2-1-3~target:Cam" + kIdsAnna) ==
          "RAPTOR:2:3|0~JOIN-2-1-34~keysRev:2~keys:4" + kStageKey + kFohKey + kBenKey + camKey);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:4|JOIN-2-1-3~target:Monitors" + kIdsAnna) ==
          "RAPTOR:2:4|404~JOIN-2-1-35~error:unknown target~keysRev:2~keys:4" + kStageKey + kFohKey + kBenKey + camKey);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:5|LEAVE-2-2-3~target:Cam" + kIdsAnna) ==
          "RAPTOR:2:5|0~LEAVE-2-2-26~keysRev:3~keys:3" + kStageKey + kFohKey + kBenKey);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:6|TALK-2-3-3~target:Anna" + kIdsAnna) ==
          "RAPTOR:2:6|422~TALK-2-3-27~error:target is the sender~keysRev:3~keys:3" + kStageKey + kFohKey + kBenKey);
}

void testTalkStopAllAndOlderCommandsSkipped() {
    Fixture fixture;
    fixture.registerAnna();
    fixture.send(fixture.annaPeer, "RAPTOR:2:8|TALK-2-3-3~target:Stage" + kIdsAnna);
    fixture.send(fixture.annaPeer, "RAPTOR:2:9|TALK-2-3-3~target:FOH" + kIdsAnna);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:12|TALK-STOP-2-4-2" + kIdsAnna) ==
          "RAPTOR:2:12|0~TALK-STOP-2-4-26~keysRev:4~keys:3" + kStageKey + kFohKey + kBenKey);
    // A delayed TALK older than the all-targets stop is skipped but answered with the state.
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:10|TALK-2-3-3~target:Stage" + kIdsAnna) ==
          "RAPTOR:2:10|0~TALK-2-3-26~keysRev:4~keys:3" + kStageKey + kFohKey + kBenKey);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:14|SET-LISTEN-VOLUME-2-5-4~target:Monitors~volume:60" + kIdsAnna).starts_with(
        "RAPTOR:2:14|404~SET-LISTEN-VOLUME-2-5-27~error:unknown target~keysRev:4"));
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:15|SET-LISTEN-VOLUME-2-5-4~target:FOH~volume:201" + kIdsAnna).starts_with(
        "RAPTOR:2:15|422~SET-LISTEN-VOLUME-2-5-27~error:volume out of range~keysRev:4"));
}

void testTalkersFollowGroupTalk() {
    Fixture fixture;
    fixture.registerAnna();
    fixture.registerBen();
    fixture.send(fixture.benPeer, "RAPTOR:2:2|TALK-2-3-3~target:Stage~clientId:" + kBenId + "~instance:b1");
    CHECK(fixture.sender.getLatestText().ends_with("|TALKERS-2-6-4~talkers:1~talkers.1.name:Ben~talkers.1.via:group~talkers.1.group:Stage"));
    CHECK(fixture.sender.sentRequests.back().session.clientId == kAnnaId);
    std::size_t sentCount = fixture.sender.sentRequests.size();
    fixture.server->onTick();
    CHECK(fixture.sender.sentRequests.size() == sentCount);
}

void testByeAndTimeoutEndSessions() {
    Fixture fixture;
    fixture.registerAnna();
    fixture.registerBen();
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:9|BYE-1-3-2" + kIdsAnna) == "RAPTOR:2:9|0~BYE-1-3-0");
    CHECK(!fixture.server->getSessionPeer({kAnnaId, kInstance}));
    CHECK(fixture.sender.droppedSessions.size() == 1);
    fixture.now += 300s;
    fixture.server->onTick();
    CHECK(!fixture.server->getSessionPeer({kBenId, "b1"}));
}

void testReloadAppliesConfigAndSendsConfChg() {
    Fixture fixture;
    fixture.registerAnna();
    std::string reloadedText = kConfigText;
    reloadedText.replace(reloadedText.find("  key \"Ben\" {}\n"), 15, "");
    reloadedText = "server {\n  rtpPort = 6000\n}\n" + reloadedText;
    fixture.writeConfig(reloadedText);
    CHECK(fixture.send(fixture.benPeer, "RAPTOR:2:18|RELOAD-3-2-0") == "RAPTOR:2:18|0~RELOAD-3-2-0");
    std::vector<std::string> confChgTexts = fixture.getSentTexts(kAnnaId, "CONF-CHG");
    CHECK(confChgTexts.size() == 1);
    CHECK(confChgTexts[0].ends_with("|CONF-CHG-3-1-41~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000" +
                                    kJitterArgs + "~keysRev:2~keys:2" + kStageKey + kFohKey + "~groups:Stage,FOH,Cam~clients:Ben,Cleo"));
    CHECK(fixture.sender.sentRequests.back().delivery == protocol::Delivery::Latest);
    CHECK(fixture.settings.server.rtpPort == 5004);
    CHECK(fixture.hasLogLine("server.rtpPort requires restart"));
    CHECK(fixture.configSeenCount == 1);
}

void testReloadInvalidConfigKeepsOld() {
    Fixture fixture;
    fixture.registerAnna();
    std::size_t sentCount = fixture.sender.sentRequests.size();
    fixture.writeConfig("grp \"x\" {}\n");
    CHECK(fixture.send(fixture.benPeer, "RAPTOR:2:18|RELOAD-3-2-0").starts_with("RAPTOR:2:18|460~RELOAD-3-2-1~error:"));
    CHECK(fixture.sender.sentRequests.size() == sentCount);
    CHECK(fixture.settings.findClient("Anna") != nullptr);
}

void testReloadFromUnknownClientForbidden() {
    Fixture fixture;
    fixture.send(fixture.benPeer, "RAPTOR:2:1|REGISTER-1-1-6~type:hardware~clientId:" + kUnknownId + "~ssrc:5~link:wifi~appVersion:2.0.0~instance:u1");
    CHECK(fixture.send(fixture.benPeer, "RAPTOR:2:2|RELOAD-3-2-2~clientId:" + kUnknownId + "~instance:u1") ==
          "RAPTOR:2:2|403~RELOAD-3-2-1~error:unknown client");
    // Not a live session: handled as sessionless.
    CHECK(fixture.send(fixture.benPeer, "RAPTOR:2:3|RELOAD-3-2-2~clientId:" + kUnknownId + "~instance:other") == "RAPTOR:2:3|0~RELOAD-3-2-0");
}

void testAddKeyEditsConfigAndSendsConfChg() {
    Fixture fixture;
    fixture.registerAnna();
    fixture.registerBen();
    fixture.send(fixture.annaPeer, "RAPTOR:2:3|JOIN-2-1-3~target:Cam" + kIdsAnna);
    std::string camKey = makeKeyArgs(2, "Cam", "group", true, false, 100, false, true);
    std::string fohKey = makeKeyArgs(3, "FOH", "group", true, false, 80, false, true);
    std::string benKey = makeKeyArgs(4, "Ben", "client", true, false, 100, false, true);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:15|ADD-KEY-3-3-4~target:Cam~position:2" + kIdsAnna) ==
          "RAPTOR:2:15|0~ADD-KEY-3-3-34~keysRev:3~keys:4" + kStageKey + camKey + fohKey + benKey);
    CHECK(fixture.readConfig().find("key \"Cam\"") != std::string::npos);
    CHECK(fixture.getSentTexts(kAnnaId, "CONF-CHG").size() == 1);
    CHECK(fixture.getSentTexts(kAnnaId, "CONF-CHG")[0].find("~keysRev:3~keys:4") != std::string::npos);
    CHECK(fixture.getSentTexts(kBenId, "CONF-CHG").size() == 1);
    CHECK(fixture.configSeenCount == 1);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:16|ADD-KEY-3-3-3~target:Ben" + kIdsAnna)
              .starts_with("RAPTOR:2:16|409~ADD-KEY-3-3-35~error:already a key~keysRev:3~keys:4"));
}

void testAddKeyRefusals() {
    Fixture fixture;
    fixture.registerAnna();
    std::string keysText = "~keysRev:1~keys:3" + kStageKey + kFohKey + kBenKey;
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:4|ADD-KEY-3-3-3~target:Monitors" + kIdsAnna) ==
          "RAPTOR:2:4|404~ADD-KEY-3-3-27~error:unknown target" + keysText);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:5|ADD-KEY-3-3-3~target:Anna" + kIdsAnna) ==
          "RAPTOR:2:5|422~ADD-KEY-3-3-27~error:target is the sender" + keysText);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:6|ADD-KEY-3-3-4~target:Cam~position:5" + kIdsAnna)
              .starts_with("RAPTOR:2:6|422~ADD-KEY-3-3-27~error:"));
    CHECK(fixture.readConfig() == kConfigText);
    CHECK(fixture.getSentTexts(kAnnaId, "CONF-CHG").empty());
}

void testRemoveKeyKeepsChangedStateAsAdhoc() {
    Fixture fixture;
    fixture.registerAnna();
    std::string benKey = makeKeyArgs(2, "Ben", "client", true, false, 100, false, true);
    std::string fohKey = makeKeyArgs(3, "FOH", "group", true, false, 80, true, false);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:17|REMOVE-KEY-3-4-3~target:FOH" + kIdsAnna) ==
          "RAPTOR:2:17|0~REMOVE-KEY-3-4-26~keysRev:2~keys:3" + kStageKey + benKey + fohKey);
    CHECK(fixture.readConfig().find("key \"FOH\"") == std::string::npos);
    CHECK(fixture.getSentTexts(kAnnaId, "CONF-CHG").size() == 1);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:18|REMOVE-KEY-3-4-3~target:FOH" + kIdsAnna)
              .starts_with("RAPTOR:2:18|404~REMOVE-KEY-3-4-27~error:not a configured key~keysRev:2"));
}

void testRemoveKeyWriteFailureChangesNothing() {
    Fixture fixture;
    fixture.saveConfigError = "server.hcl: write failed";
    fixture.registerAnna();
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:17|REMOVE-KEY-3-4-3~target:FOH" + kIdsAnna) ==
          "RAPTOR:2:17|500~REMOVE-KEY-3-4-27~error:server.hcl\\c write failed~keysRev:1~keys:3" + kStageKey + kFohKey + kBenKey);
    CHECK(fixture.readConfig() == kConfigText);
}

void testRemoveKeyStateFailureRevertsConfig() {
    Fixture fixture;
    fixture.keyStateDb->setSaveFunction([](const hcl::HclDocument&, const std::string&) {
        return std::optional<hcl::HclError>(hcl::HclError{hcl::HclError::Kind::Io, "state.hcl: write failed"});
    });
    fixture.registerAnna();
    int configSeenBefore = fixture.configSeenCount;
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:17|REMOVE-KEY-3-4-3~target:FOH" + kIdsAnna) ==
          "RAPTOR:2:17|500~REMOVE-KEY-3-4-27~error:state.hcl\\c write failed; nothing changed~keysRev:1~keys:3" + kStageKey + kFohKey +
              kBenKey);
    CHECK(fixture.readConfig() == kConfigText);
    CHECK(fixture.configSeenCount == configSeenBefore + 1);
    CHECK(fixture.getSentTexts(kAnnaId, "CONF-CHG").empty());
}

void testRemoveKeyRevertFailureLogsLoudly() {
    Fixture fixture;
    fixture.keyStateDb->setSaveFunction([](const hcl::HclDocument&, const std::string&) {
        return std::optional<hcl::HclError>(hcl::HclError{hcl::HclError::Kind::Io, "state.hcl: write failed"});
    });
    fixture.failingConfigSaveNumber = 2;
    fixture.registerAnna();
    std::string response = fixture.send(fixture.annaPeer, "RAPTOR:2:17|REMOVE-KEY-3-4-3~target:FOH" + kIdsAnna);
    CHECK(response.starts_with("RAPTOR:2:17|500~REMOVE-KEY-3-4-27~error:state.hcl\\c write failed; config revert failed\\c "
                               "server.hcl\\c revert failed~"));
    CHECK(fixture.hasLogLine("CONFIG REVERT FAILED"));
}

void testAlarmForwardsAndRefuses() {
    Fixture fixture;
    fixture.registerAnna();
    fixture.registerBen();
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:19|ALARM-4-3-4~target:Ben~duration:5" + kIdsAnna) == "RAPTOR:2:19|0~ALARM-4-3-0");
    CHECK(fixture.sender.getLatestText().ends_with("|ALARM-4-3-2~from:Anna~duration:5"));
    CHECK(fixture.sender.sentRequests.back().session.clientId == kBenId);
    CHECK(fixture.sender.sentRequests.back().delivery == protocol::Delivery::Resend);
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:20|ALARM-4-3-4~target:Stage~duration:5" + kIdsAnna) ==
          "RAPTOR:2:20|422~ALARM-4-3-1~error:target is a group");
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:21|ALARM-4-3-4~target:Cleo~duration:10" + kIdsAnna) ==
          "RAPTOR:2:21|480~ALARM-4-3-1~error:target not connected");
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:22|ALARM-4-3-4~target:Monitors~duration:5" + kIdsAnna) ==
          "RAPTOR:2:22|404~ALARM-4-3-1~error:unknown target");
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:23|ALARM-4-3-4~target:Ben~duration:61" + kIdsAnna) ==
          "RAPTOR:2:23|422~ALARM-4-3-1~error:duration out of range");
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:24|ALARM-4-3-4~target:Anna~duration:0" + kIdsAnna) == "RAPTOR:2:24|0~ALARM-4-3-0");
    CHECK(fixture.sender.getLatestText().ends_with("|ALARM-4-3-2~from:Anna~duration:0"));
    fixture.send(fixture.benPeer, "RAPTOR:2:1|REGISTER-1-1-6~type:hardware~clientId:" + kUnknownId + "~ssrc:5~link:wifi~appVersion:2.0.0~instance:u1");
    CHECK(fixture.send(fixture.benPeer, "RAPTOR:2:2|ALARM-4-3-4~target:Ben~duration:5~clientId:" + kUnknownId + "~instance:u1") ==
          "RAPTOR:2:2|403~ALARM-4-3-1~error:unknown client");
}

void testSetVolumeAndGainFrames() {
    Fixture fixture;
    fixture.registerAnna();
    CHECK(fixture.server->sendSetVolume("Anna", 80));
    CHECK(fixture.sender.getLatestText().ends_with("|SET-VOLUME-4-1-1~volume:80"));
    CHECK(fixture.sender.sentRequests.back().delivery == protocol::Delivery::Resend);
    CHECK(fixture.server->sendSetGain("Anna", 120));
    CHECK(fixture.sender.getLatestText().ends_with("|SET-GAIN-4-2-1~gain:120"));
    CHECK(fixture.sender.sentRequests.back().session.clientId == kAnnaId);
    CHECK(!fixture.server->sendSetVolume("Ben", 80));
    CHECK(!fixture.server->sendSetGain("Monitors", 80));
}

// The keysRev arg of a frame text.
int getKeysRev(const std::string& frameText) {
    std::size_t start = frameText.find("~keysRev:") + 9;
    return std::stoi(frameText.substr(start, frameText.find('~', start) - start));
}

void testAdminJoinThenAppliedClientLeaveDropsSlot() {
    Fixture fixture;
    fixture.registerAnna();
    fixture.send(fixture.annaPeer, "RAPTOR:2:5|LEAVE-2-2-3~target:Stage" + kIdsAnna);
    CHECK(!fixture.server->setAdminHear("Anna", "Stage", true));
    std::string stageOff = makeKeyArgs(1, "Stage", "group", false, false, 100, false, true);
    CHECK(fixture.sender.getLatestText().ends_with("|JOIN-2-1-27~target:Stage~keysRev:3~keys:3" + kStageKey + kFohKey + kBenKey));
    CHECK(fixture.sender.sentRequests.back().delivery == protocol::Delivery::State);
    control::RequestHandle adminHandle = fixture.sender.sentRequests.size();
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:8|LEAVE-2-2-3~target:Stage" + kIdsAnna) ==
          "RAPTOR:2:8|0~LEAVE-2-2-26~keysRev:4~keys:3" + stageOff + kFohKey + kBenKey);
    CHECK(fixture.sender.cancelledHandles == std::vector<control::RequestHandle>{adminHandle});
}

void testAdminJoinKeepsSlotWhenClientLeaveSkipped() {
    Fixture fixture;
    fixture.registerAnna();
    fixture.send(fixture.annaPeer, "RAPTOR:2:6|LEAVE-2-2-3~target:Stage" + kIdsAnna);
    CHECK(!fixture.server->setAdminHear("Anna", "Stage", true));
    // A delayed older LEAVE is skipped: the admin slot stays.
    CHECK(fixture.send(fixture.annaPeer, "RAPTOR:2:5|LEAVE-2-2-3~target:Stage" + kIdsAnna) ==
          "RAPTOR:2:5|0~LEAVE-2-2-26~keysRev:3~keys:3" + kStageKey + kFohKey + kBenKey);
    CHECK(fixture.sender.cancelledHandles.empty());
    // The client's answer clears the slot, so a later applied LEAVE cancels nothing.
    fixture.sender.sentRequests.back().onResponse(protocol::Frame{});
    fixture.send(fixture.annaPeer, "RAPTOR:2:7|LEAVE-2-2-3~target:Stage" + kIdsAnna);
    CHECK(fixture.sender.cancelledHandles.empty());
}

void testClientLeaveThenAdminJoinApplies() {
    Fixture fixture;
    fixture.registerAnna();
    fixture.send(fixture.annaPeer, "RAPTOR:2:6|LEAVE-2-2-3~target:Stage" + kIdsAnna);
    CHECK(!fixture.server->setAdminHear("Anna", "Stage", true));
    CHECK(fixture.keyStateDb->getKeys(fixture.settings, "Anna")[0].hear);
    // A newer admin command replaces the pending one.
    CHECK(!fixture.server->setAdminHear("Anna", "Stage", false));
    CHECK(fixture.sender.cancelledHandles.size() == 1);
    CHECK(!fixture.keyStateDb->getKeys(fixture.settings, "Anna")[0].hear);
}

void testAdminTalkStopAllAndVolumeFrames() {
    Fixture fixture;
    fixture.registerAnna();
    CHECK(!fixture.server->setAdminTalk("Anna", "Stage", true));
    CHECK(fixture.sender.getLatestText().find("|TALK-2-3-27~target:Stage~keysRev:2~") != std::string::npos);
    CHECK(!fixture.server->stopAdminTalkAll("Anna"));
    CHECK(fixture.sender.getLatestText().ends_with("|TALK-STOP-2-4-26~keysRev:3~keys:3" + kStageKey + kFohKey + kBenKey));
    CHECK(fixture.sender.cancelledHandles.size() == 1);
    CHECK(!fixture.server->setAdminListenVolume("Anna", "FOH", 60));
    CHECK(fixture.sender.getLatestText().find("|SET-LISTEN-VOLUME-2-5-28~target:FOH~volume:60~keysRev:4~") != std::string::npos);
    CHECK(fixture.server->setAdminHear("Nobody", "Stage", true)->kind == v2::KeyStateError::Kind::NotFound);
    CHECK(fixture.server->setAdminHear("Anna", "Monitors", true)->kind == v2::KeyStateError::Kind::NotFound);
    CHECK(fixture.server->setAdminHear("Anna", "Anna", true)->kind == v2::KeyStateError::Kind::InvalidArgument);
    // Offline clients change state without a frame.
    std::size_t sentCount = fixture.sender.sentRequests.size();
    CHECK(!fixture.server->setAdminHear("Ben", "Stage", false));
    CHECK(fixture.sender.sentRequests.size() == sentCount);
}

void testAdminTargetTalkWaitsForTalkStopAll() {
    Fixture fixture;
    fixture.registerAnna();
    CHECK(!fixture.server->stopAdminTalkAll("Anna"));
    std::size_t stopAllIndex = fixture.sender.sentRequests.size() - 1;
    CHECK(fixture.sender.sentRequests[stopAllIndex].request.command == "TALK-STOP");
    std::size_t sentCount = fixture.sender.sentRequests.size();
    CHECK(!fixture.server->setAdminTalk("Anna", "Stage", true));
    CHECK(fixture.getSentTexts(kAnnaId, "TALK").empty());
    CHECK(fixture.keyStateDb->getKeys(fixture.settings, "Anna")[0].talk);
    // A newer held command replaces the older one.
    CHECK(!fixture.server->setAdminTalk("Anna", "Stage", false));
    CHECK(!fixture.server->setAdminTalk("Anna", "Stage", true));
    CHECK(fixture.sender.cancelledHandles.empty());
    // Only TALKERS went out while the target slot was held.
    for (std::size_t index = sentCount; index < fixture.sender.sentRequests.size(); ++index) {
        CHECK(fixture.sender.sentRequests[index].request.command == "TALKERS");
    }
    fixture.sender.sentRequests[stopAllIndex].onResponse(protocol::Frame{});
    std::vector<std::string> talkTexts = fixture.getSentTexts(kAnnaId, "TALK");
    CHECK(talkTexts.size() == 1);
    CHECK(talkTexts[0].find("|TALK-2-3-27~target:Stage~keysRev:4~") != std::string::npos);
}

void testClientTalkStopAllDropsHeldTargetTalk() {
    Fixture fixture;
    fixture.registerAnna();
    CHECK(!fixture.server->stopAdminTalkAll("Anna"));
    CHECK(!fixture.server->setAdminTalk("Anna", "Stage", true));
    CHECK(fixture.getSentTexts(kAnnaId, "TALK").empty());
    fixture.send(fixture.annaPeer, "RAPTOR:2:5|TALK-STOP-2-4-2" + kIdsAnna);
    CHECK(!fixture.keyStateDb->getKeys(fixture.settings, "Anna")[0].talk);
    CHECK(fixture.getSentTexts(kAnnaId, "TALK").empty());
}

void testKeysRevGoesUpOnEveryChange() {
    Fixture fixture;
    std::vector<int> keysRevs{getKeysRev(fixture.registerAnna())};
    keysRevs.push_back(getKeysRev(fixture.send(fixture.annaPeer, "RAPTOR:2:3|JOIN-2-1-3~target:Cam" + kIdsAnna)));
    fixture.server->setAdminTalk("Anna", "Cam", true);
    keysRevs.push_back(getKeysRev(fixture.sender.getLatestText()));
    keysRevs.push_back(getKeysRev(fixture.send(fixture.annaPeer, "RAPTOR:2:4|ADD-KEY-3-3-3~target:Cam" + kIdsAnna)));
    keysRevs.push_back(getKeysRev(fixture.send(fixture.annaPeer, "RAPTOR:2:5|TALK-STOP-2-4-2" + kIdsAnna)));
    keysRevs.push_back(getKeysRev(fixture.send(fixture.annaPeer, "RAPTOR:2:6|REMOVE-KEY-3-4-3~target:Cam" + kIdsAnna)));
    CHECK((keysRevs == std::vector<int>{1, 2, 3, 4, 5, 6}));
    // No change, no new keysRev.
    CHECK(getKeysRev(fixture.send(fixture.annaPeer, "RAPTOR:2:7|TALK-STOP-2-4-2" + kIdsAnna)) == 6);
}

} // namespace

int main() {
    testRegisterResponseMatchesExample();
    testUnknownClientAndSsrcConflict();
    testPingMovesPeerOnlyOnRisingFrameId();
    testPeerMoveLogsAndNotifiesRouting();
    testJoinAdhocLifecycle();
    testTalkStopAllAndOlderCommandsSkipped();
    testTalkersFollowGroupTalk();
    testByeAndTimeoutEndSessions();
    testReloadAppliesConfigAndSendsConfChg();
    testReloadInvalidConfigKeepsOld();
    testReloadFromUnknownClientForbidden();
    testAddKeyEditsConfigAndSendsConfChg();
    testAddKeyRefusals();
    testRemoveKeyKeepsChangedStateAsAdhoc();
    testRemoveKeyWriteFailureChangesNothing();
    testRemoveKeyStateFailureRevertsConfig();
    testRemoveKeyRevertFailureLogsLoudly();
    testAlarmForwardsAndRefuses();
    testSetVolumeAndGainFrames();
    testAdminJoinThenAppliedClientLeaveDropsSlot();
    testAdminJoinKeepsSlotWhenClientLeaveSkipped();
    testClientLeaveThenAdminJoinApplies();
    testAdminTalkStopAllAndVolumeFrames();
    testAdminTargetTalkWaitsForTalkStopAll();
    testClientTalkStopAllDropsHeldTargetTalk();
    testKeysRevGoesUpOnEveryChange();
    std::puts("server_v2_test: all passed");
}
