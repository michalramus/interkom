// ServerCore: sessions become mix graph changes, REGISTER answers and state records.

#include "check.hpp"
#include "server/ServerCore.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

const std::string kAnna = "3f2b8c1e-9d4a-4e7b-8f21-6c5d0a9b7e13";
const std::string kBen = "a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01";
const std::string kCleo = "7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f";
const std::string kStranger = "0e9d8c7b-6a5f-4e3d-8c2b-1a0f9e8d7c6b";

// The config behind the commands.md REGISTER example.
const std::string kServerText = "client \"" + kAnna + "\" { name = \"Anna\" }\n" +
                                "client \"" + kBen + "\" { name = \"Ben\" }\n" +
                                "client \"" + kCleo + "\" { name = \"Cleo\" }\n" +
                                "group \"stage\" {\n  name = \"Stage: left|right\"\n  members = [\"" + kAnna +
                                "\", \"" + kBen + "\"]\n}\n" +
                                "group \"foh\" {\n  name = \"FOH\"\n  members = [\"" + kAnna + "\", \"" + kCleo +
                                "\"]\n}\n";

const std::string kStateText = "client \"" + kAnna + "\" {\n  group \"foh\" {\n    mute = true\n    volume = 80\n  }\n}\n";

// The same clients with link profiles and Cleo forced to wifi.
const std::string kProfileText = "jitter \"ethernet\" { storeChunks = 300 }\n"
                                 "jitter \"wifi\" { storeChunks = 500 }\n"
                                 "client \"" + kBen + "\" { name = \"Ben\" }\n" +
                                 "client \"" + kCleo + "\" {\n  name = \"Cleo\"\n  link = \"wifi\"\n}\n";

const char* kKnownExample =
    "RAPTOR:1:1|0~REGISTER-1-1-35~serverRtpPort:5004~versions:1~known:1~name:Anna~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:stage,foh~groups.stage.name:Stage\\c left\\pright~groups.stage.mute:0~groups.stage.deaf:0~groups.stage.volume:100~groups.foh.name:FOH~groups.foh.mute:1~groups.foh.deaf:0~groups.foh.volume:80~clients:a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01,7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f~clients.a1c4e9f0-2b7d-4c3e-9a8f-5e6d7c8b9a01.name:Ben~clients.7d9e0f12-3a4b-4c5d-8e6f-1a2b3c4d5e6f.name:Cleo";

const char* kUnknownExample =
    "RAPTOR:1:1|0~REGISTER-1-1-25~serverRtpPort:5004~versions:1~known:0~name:~audio.sampleRate:12000~audio.framesPerChunk:32~ping.intervalMs:1000~jitter.depthLevelsChunks:2,4,10,40~jitter.startLevel:1~jitter.inboxChunks:256~jitter.storeChunks:256~jitter.resyncChunks:200~jitter.growLateEvents:3~jitter.growLateRunChunks:20~jitter.growWindowMs:1000~jitter.shrinkHoldMs:5000~jitter.shrinkMarginChunks:1~jitter.shrinkAllowedLost:2~jitter.depthSmoothingPulls:400~jitter.adjustDeadbandSamples:16~jitter.adjustEveryPulls:2~jitter.marginFromChunks:10~jitter.maxHoleChunks:8~groups:~clients:";

// Records the graph a MixEngine would hold; refuses the next refusedCallCount calls.
struct FakeGraph : AudioGraph {
    struct SourceRecord {
        std::uint32_t ssrc = 0;
        JitterConfig jitter;
    };
    struct ListenerRecord {
        UdpEndpoint endpoint;
        std::uint32_t serverSsrc = 0;
    };

    std::map<std::string, SourceRecord> sources;
    std::map<std::string, ListenerRecord> listeners;
    std::optional<Routing> latestRouting;
    int refusedCallCount = 0;

    bool isRefused() {
        if (refusedCallCount == 0) return false;
        --refusedCallCount;
        return true;
    }
    bool addSource(const std::string& clientId, std::uint32_t ssrc, const JitterConfig& jitterConfig,
                   const InputDspConfig&) override {
        if (isRefused() || sources.contains(clientId)) return false;
        sources[clientId] = {ssrc, jitterConfig};
        return true;
    }
    bool removeSource(const std::string& clientId) override { return !isRefused() && sources.erase(clientId) == 1; }
    bool addListener(const std::string& clientId, const UdpEndpoint& endpoint, std::uint32_t serverSsrc,
                     const OutputDspConfig&) override {
        if (isRefused() || listeners.contains(clientId)) return false;
        listeners[clientId] = {endpoint, serverSsrc};
        return true;
    }
    bool removeListener(const std::string& clientId) override { return listeners.erase(clientId) == 1; }
    bool applyRouting(const Routing& routing) override {
        if (isRefused()) return false;
        latestRouting = routing;
        return true;
    }
};

ServerSettings loadSettings(const std::string& text) {
    ServerLoadResult loaded = ServerConfigFile::parse(text, "server.hcl");
    if (!loaded.isOk()) std::cerr << *loaded.error << "\n";
    CHECK(loaded.isOk());
    return *loaded.settings;
}

StateDb loadState(const std::string& text) {
    StateLoadResult loaded = StateDb::parse(text, "state.hcl");
    CHECK(loaded.isOk());
    return std::move(*loaded.db);
}

control::Session makeSession(const std::string& clientId, std::uint32_t ssrc, control::LinkType link = control::LinkType::Ethernet,
                             std::uint16_t rtpPort = 6001) {
    control::Session session;
    session.clientId = clientId;
    session.connectionId = 1;
    session.peerAddress = "127.0.0.1";
    session.rtpPort = rtpPort;
    session.ssrc = ssrc;
    session.link = link;
    session.isKnown = clientId != kStranger;
    return session;
}

bool isSameEndpoint(const UdpEndpoint& endpoint, const std::string& address, std::uint16_t port) {
    const auto expectedEndpoint = RtpDemuxReceiver::resolveEndpoint(address, port);
    CHECK(expectedEndpoint.has_value());
    return endpoint.length == expectedEndpoint->length &&
           std::memcmp(endpoint.storage.data(), expectedEndpoint->storage.data(), endpoint.length) == 0;
}

std::vector<std::string> getMixIds(const FakeGraph& graph, const std::string& listenerId) {
    std::vector<std::string> mixIds;
    for (const MixSource& mixSource : graph.latestRouting->getMix(listenerId)) mixIds.push_back(mixSource.clientId);
    return mixIds;
}

// The args after serverRtpPort and versions, which ServerProtocol adds itself.
control::FrameArgs getExampleConfigArgs(const char* exampleLine) {
    protocol::DecodeResult decoded = protocol::decode(exampleLine);
    CHECK(decoded.isOk());
    control::FrameArgs exampleArgs = decoded.frame->args;
    CHECK(exampleArgs.size() >= 2 && exampleArgs[0].first == "serverRtpPort" && exampleArgs[1].first == "versions");
    exampleArgs.erase(exampleArgs.begin(), exampleArgs.begin() + 2);
    return exampleArgs;
}

void printArgs(const control::FrameArgs& args) {
    for (const auto& [key, value] : args) std::cerr << "  " << key << "=" << value << "\n";
}

// Fixed collaborators for one test.
struct Fixture {
    ServerSettings settings;
    StateDb stateDb;
    FakeGraph graph;
    std::vector<std::string> logLines;
    std::uint32_t nextRandomNumber = 0;
    ServerCore core;

    explicit Fixture(const std::string& serverText = kServerText, const std::string& stateText = kStateText)
        : settings(loadSettings(serverText)), stateDb(loadState(stateText)),
          core(settings, stateDb, graph,
               ServerCoreOptions{.makeRandomNumber = [this] { return nextRandomNumber++; },
                                 .getNow = [] { return StateTime{std::chrono::seconds(1'800'000'000)}; },
                                 .writeLog = [this](const std::string& line) { logLines.push_back(line); }}) {}
};

void testRegisterAddsSourceAndListener() {
    Fixture fixture;
    fixture.core.onSessionStarted(makeSession(kAnna, 1001, control::LinkType::Ethernet, 6001));
    CHECK(fixture.graph.sources.size() == 1);
    CHECK(fixture.graph.sources.at(kAnna).ssrc == 1001);
    CHECK(fixture.graph.listeners.size() == 1);
    CHECK(isSameEndpoint(fixture.graph.listeners.at(kAnna).endpoint, "127.0.0.1", 6001));
    CHECK(fixture.graph.listeners.at(kAnna).serverSsrc != 0); // the first random number is 0
    CHECK(fixture.graph.latestRouting.has_value());
    CHECK(!fixture.core.hasPendingChanges());
    CHECK(fixture.core.getSessionClientIds() == std::vector<std::string>{kAnna});
}

void testBadListenerAddressIsLoggedOnce() {
    Fixture fixture;
    control::Session badSession = makeSession(kAnna, 1001);
    badSession.peerAddress = "not an address";
    fixture.core.onSessionStarted(badSession);
    fixture.core.onSessionStarted(makeSession(kBen, 1002));
    fixture.core.retryPendingChanges();
    CHECK(fixture.logLines.size() == 1);
    CHECK(!fixture.graph.listeners.contains(kAnna) && fixture.graph.listeners.contains(kBen));
}

void testServerSsrcAvoidsOtherSsrcs() {
    Fixture fixture;
    fixture.nextRandomNumber = 1001; // collides with the client SSRC first
    fixture.core.onSessionStarted(makeSession(kAnna, 1001));
    CHECK(fixture.graph.listeners.at(kAnna).serverSsrc == 1002);
    fixture.nextRandomNumber = 1002; // collides with Anna's server SSRC first
    fixture.core.onSessionStarted(makeSession(kBen, 5));
    CHECK(fixture.graph.listeners.at(kBen).serverSsrc == 1003);
}

void testJitterProfileFollowsLink() {
    Fixture fixture{kProfileText, ""};
    fixture.core.onSessionStarted(makeSession(kBen, 1, control::LinkType::Ethernet));
    CHECK(fixture.graph.sources.at(kBen).jitter.storeChunks == 300);
    fixture.core.onSessionStarted(makeSession(kCleo, 3, control::LinkType::Ethernet)); // forced to wifi
    CHECK(fixture.graph.sources.at(kCleo).jitter.storeChunks == 500);
    fixture.core.onSessionEnded(makeSession(kBen, 1), control::SessionEndReason::Replaced);
    fixture.core.onSessionStarted(makeSession(kBen, 2, control::LinkType::Wifi));
    CHECK(fixture.graph.sources.at(kBen).jitter.storeChunks == 500);
}

void testRoutingHoldsOnlySessions() {
    Fixture fixture;
    fixture.core.onSessionStarted(makeSession(kAnna, 1001));
    fixture.core.onSessionStarted(makeSession(kBen, 1002, control::LinkType::Ethernet, 6002));
    CHECK(getMixIds(fixture.graph, kBen) == std::vector<std::string>{kAnna});
    CHECK(getMixIds(fixture.graph, kAnna) == std::vector<std::string>{kBen});
    CHECK(getMixIds(fixture.graph, kCleo).empty());
}

void testMuteInStateIsNotHeard() {
    Fixture fixture;
    fixture.core.onSessionStarted(makeSession(kAnna, 1001));
    fixture.core.onSessionStarted(makeSession(kCleo, 1003, control::LinkType::Ethernet, 6003));
    CHECK(getMixIds(fixture.graph, kCleo).empty()); // Anna is muted in foh
    CHECK(getMixIds(fixture.graph, kAnna) == std::vector<std::string>{kCleo});
}

void testReplacedSessionSwapsSsrc() {
    Fixture fixture;
    fixture.core.onSessionStarted(makeSession(kAnna, 1001));
    const control::Session oldSession = makeSession(kAnna, 1001);
    fixture.core.onSessionEnded(oldSession, control::SessionEndReason::Replaced);
    fixture.core.onSessionStarted(makeSession(kAnna, 2002, control::LinkType::Ethernet, 7002));
    CHECK(fixture.graph.sources.at(kAnna).ssrc == 2002);
    CHECK(isSameEndpoint(fixture.graph.listeners.at(kAnna).endpoint, "127.0.0.1", 7002));
}

void testByeAndTimeoutRemove() {
    Fixture fixture;
    fixture.core.onSessionStarted(makeSession(kAnna, 1001));
    fixture.core.onSessionStarted(makeSession(kBen, 1002));
    fixture.core.onSessionEnded(makeSession(kAnna, 1001), control::SessionEndReason::Bye);
    fixture.core.onSessionEnded(makeSession(kBen, 1002), control::SessionEndReason::Timeout);
    CHECK(fixture.graph.sources.empty());
    CHECK(fixture.graph.listeners.empty());
    CHECK(fixture.core.getSessionClientIds().empty());
}

void testRefusedChangeIsRetried() {
    Fixture fixture;
    fixture.core.onSessionStarted(makeSession(kAnna, 1001));
    fixture.graph.refusedCallCount = 1;
    fixture.core.onSessionStarted(makeSession(kBen, 1002));
    CHECK(fixture.core.hasPendingChanges());
    fixture.core.retryPendingChanges();
    CHECK(!fixture.core.hasPendingChanges());
    CHECK(fixture.graph.sources.size() == 2 && fixture.graph.listeners.size() == 2);
    CHECK(getMixIds(fixture.graph, kAnna) == std::vector<std::string>{kBen});

    fixture.graph.refusedCallCount = 1; // the removal of Anna's source
    fixture.core.onSessionEnded(makeSession(kAnna, 1001), control::SessionEndReason::Bye);
    CHECK(fixture.core.hasPendingChanges());
    fixture.core.retryPendingChanges();
    CHECK(!fixture.graph.sources.contains(kAnna) && !fixture.graph.listeners.contains(kAnna));
    CHECK(getMixIds(fixture.graph, kBen).empty());
}

void testKnownRegisterArgsMatchSpec() {
    Fixture fixture;
    const control::FrameArgs args = fixture.core.buildRegisterResponseArgs(makeSession(kAnna, 1, control::LinkType::Wifi));
    if (args != getExampleConfigArgs(kKnownExample)) printArgs(args);
    CHECK(args == getExampleConfigArgs(kKnownExample));
}

void testUnknownRegisterArgsMatchSpec() {
    Fixture fixture;
    const control::FrameArgs args = fixture.core.buildRegisterResponseArgs(makeSession(kStranger, 1));
    if (args != getExampleConfigArgs(kUnknownExample)) printArgs(args);
    CHECK(args == getExampleConfigArgs(kUnknownExample));
}

void testUnknownClientIsLoggedAndRecorded() {
    const fs::path statePath = fs::temp_directory_path() /
                               ("interkom_server_core_" +
                                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".hcl");
    StateLoadResult loaded = StateDb::loadFile(statePath.string());
    CHECK(loaded.isOk());
    const ServerSettings settings = loadSettings(kServerText);
    FakeGraph graph;
    std::vector<std::string> logLines;
    ServerCore core{settings, *loaded.db, graph,
                    ServerCoreOptions{.makeRandomNumber = [] { return 7u; },
                                      .getNow = [] { return StateTime{std::chrono::seconds(1'800'000'000)}; },
                                      .writeLog = [&](const std::string& line) { logLines.push_back(line); }}};
    control::Session session = makeSession(kStranger, 9, control::LinkType::Wifi);
    session.peerAddress = "10.0.0.5";
    core.onSessionStarted(session);
    core.onUnknownClient(session);
    CHECK(graph.sources.empty() && graph.listeners.empty());
    CHECK(logLines == std::vector<std::string>{"unknown client " + kStranger + " from 10.0.0.5 (wifi, desktop)"});

    StateLoadResult reloaded = StateDb::loadFile(statePath.string());
    CHECK(reloaded.isOk());
    const auto& unknownClients = reloaded.db->getUnknownClients();
    CHECK(unknownClients.contains(kStranger));
    CHECK(unknownClients.at(kStranger).link == "wifi" && unknownClients.at(kStranger).type == "desktop");
    CHECK(unknownClients.at(kStranger).firstSeen == formatIsoUtc(StateTime{std::chrono::seconds(1'800'000'000)}));
    std::error_code ignored;
    fs::remove(statePath, ignored);
}

} // namespace

int main() {
    testRegisterAddsSourceAndListener();
    testBadListenerAddressIsLoggedOnce();
    testServerSsrcAvoidsOtherSsrcs();
    testJitterProfileFollowsLink();
    testRoutingHoldsOnlySessions();
    testMuteInStateIsNotHeard();
    testReplacedSessionSwapsSsrc();
    testByeAndTimeoutRemove();
    testRefusedChangeIsRetried();
    testKnownRegisterArgsMatchSpec();
    testUnknownRegisterArgsMatchSpec();
    testUnknownClientIsLoggedAndRecorded();
    std::cout << "server_core: all tests passed\n";
    return 0;
}
